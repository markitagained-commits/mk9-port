# Open issues (MK9 Android)

GitHub Issues are turned off on this fork, so the issue list lives here until they are enabled. One section per
issue; close one by deleting it in the commit that fixes it. See HANDOFF.md for context and the owner's rules.

## 1. Extractor: export shaders from the ISO
Port `ue3_shader_scan` to Java in `android/xex-extractor/`, scan `Asset/*.xxx`, write `mk9_shaders.bin` to Downloads.
Done when: the real ISO yields 7,037 containers. (Branch `xex-extractor`, in progress.)

## 2. Remaining 5 Direct3D shaders
They only appear at run time. Try `find_shader_microcode` on `default.xex`. Unverified.

## 3. Linux build path for the private sandbox build
`tools/codegen.sh` + NDK arm64 build on Linux x86_64 with no PowerShell, from a supplied `default.xex`. Output an APK.

## 4. Bake the full shader cache into the APK
Run XenosRecomp + DXC on `mk9_shaders.bin` in the sandbox, generate `shader_cache.cpp`, compile it in.

## 5. Shader preload screen before the game opens
Compile every pipeline from the baked cache on a loading screen with progress before gameplay; persist
`cache/renut_pipelines.bin`. Second launch must skip straight in.

## 6. Finish or fold the libmain/libmk9game split
Branch `android-game-split-wip` (`7525279`) is unbuilt. Since the game APK is now built privately, either finish
the dlopen split (verify W^X on targetSdk 34) or fold back into one APK. Decide, then make it compile.

## 7. First device test on Galaxy A16
Real 7.27 GB ISO extraction, launch, background/resume, RSS on Low/Low720. Log results in docs/android.md.

## 8. Memory reduction
Measure RSS on device first; then cut texture budget and heap. Realistic floor ~1 GB (estimate).

## 9. In-game live settings menu
Settings currently apply on next start.

## 10. Performance settings (must be REAL)
Dynamic resolution (360p/540p steps), pin game threads to big cores, toggles for shadows/bloom/DOF/motion blur, max
texture size. Owner's rule: every setting must change what the renderer actually does. Before shipping one, prove it
on device or in a capture (FPS/RSS/GPU time before vs after, or a screenshot diff). No placeholder or no-op toggles;
hide any setting that isn't wired yet.

## 11. Hand-port ReXGlue v0.10.1-v0.12.0 fixes
Movie packing, CPU edge cases, GPU draw sizing. Fork vendors SDK at v0.10.0.

## 12. Touch controls polish
Per-fighter special-move files; touch layout editor UI (save/load already exists).
