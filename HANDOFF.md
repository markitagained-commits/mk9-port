# MK9 Android port: handoff for the next developer / AI

Updated 2026-11-28. Read this first. Owner's rules are at the bottom and are not optional.

## Goal

Mortal Kombat Komplete Edition (Xbox 360, title `575207FD`, `default.xex` v0.0.0.8) running natively on Android
phones (first target: Samsung Galaxy A16), built with the ReXGlue static-recompilation method this fork inherits
from `Thorhax/mk9-nx`. Game data comes only from the owner's own ISO on her phone.

## Branches

| Branch | State |
|---|---|
| `master` | Untouched upstream. Never push here. |
| `android-port` | Main Android work. CI (`.github/workflows/android.yml`): `sdk` + `setup-ui` green on run 46159414286 (`8b5dd6d`); `apk` job never run (needs game-derived inputs). Has: Android SDK layer, touch pad, setup screen (ISO -> `game_root/` extractor), launcher, settings, presets, lifecycle, docs/android.md. |
| `android-game-split-wip` | `7525279`, UNBUILT WIP. Splits a code-free `libmain.so` (runtime, renderer, UI) from a per-user `libmk9game.so` (generated game code) loaded with dlopen, with a small C ABI (`app/src/android_game/`, `tools/android_game_abi.py`, `tools/build_game_module.sh`). Needs to be compiled and fixed. |
| `xex-extractor` | Tiny standalone app `android/xex-extractor/` (pick ISO -> saves `default.xex` to Downloads). CI green, released at tag `xex-extractor`. Shader-export button in progress. |

## Current plan (owner's choice)

1. Owner runs the extractor app on her phone and sends `default.xex` (and a shader export file) to Hark in chat.
2. Hark runs codegen + builds the arm64 APK in its PRIVATE sandbox (not GitHub, not CI) and gives the APK only to
   her. No compiling on the phone, no PC involved.
3. On first launch the game app unpacks her ISO into `Android/data/com.markita.mk9/files/game_root/` (one ISO pick,
   no all-files permission), then plays from those folders.
4. All shaders must be compiled before the game opens: compile the Renut SPIR-V shader cache in the sandbox from
   her shader export and bake it into the APK, then warm the Vulkan pipeline cache on a loading screen before
   gameplay starts.

## What needs to be done next (ranked)

1. **Shader export** in the extractor: port `ue3_shader_scan` to Java, scan `Asset/*.xxx` in the ISO
   (7,037 of 7,042 containers), write `mk9_shaders.bin` to Downloads. Find the remaining 5 Direct3D shaders
   (`find_shader_microcode` on default.xex, unverified).
2. **Linux build path**: make codegen (`tools/codegen.sh`) and the arm64 NDK build run on Linux x86_64 without
   PowerShell, so the sandbox can build the APK from a supplied `default.xex`.
3. **Finish the split** on `android-game-split-wip` (or fold the game module back into one private APK, since the
   APK is now built privately): get it compiling, verify dlopen/W^X on targetSdk 34.
4. **Shader preload screen** in the game app: compile all pipelines from the baked cache before entering the game,
   with progress; persist `VkPipelineCache` in `cache/renut_pipelines.bin`.
5. **First real device test** on the A16: extraction of the real 7.27 GB ISO, launch, resume, memory on Low presets.
6. Memory: measure RSS on device, then cut texture budgets / heap. (Owner asked about 512 MB like the 360; ~1 GB is
   the realistic floor estimate, unmeasured. Owner declined an "Ultra Low" preset.)
7. Live in-game settings menu; dynamic resolution; big-core thread pinning; renderer toggles (shadows, bloom/DOF).
8. Hand-port ReXGlue v0.10.1-v0.12.0 fixes (fork vendors SDK at v0.10.0).
9. Per-fighter special-move files; touch layout editor UI.

## Dropped (owner said no; do not redo)

- Compiling the game on the phone (Termux) - dropped.
- Uploading `default.xex`/ISO to any GitHub repo, release, secret URL, or cloud CI - refused.
- Auto-finding the ISO with all-files access - declined; keep the one-tap ISO pick.
- "Ultra Low" ~1 GB preset - declined for now.

## Owner's rules

- Never commit, push, or upload game data or anything generated from it (generated C++, shader caches, xex, ISO).
- The only place game files may go is Hark's private sandbox, and the built game APK goes only to the owner.
- Public builds/releases must contain zero game code.
- Never push to `master`. Draft PRs only.
- Don't claim "done" or "compiles" until CI or a real build confirms it.
- Keep it fast; the owner wants short, honest updates.
