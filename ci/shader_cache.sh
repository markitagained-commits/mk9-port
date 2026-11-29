#!/usr/bin/env bash
# The translated shader cache from shaders.bin (release "inputs"): unpack (tools/mk9_shaders_import.py), then the same
# two passes as gpu.cmake's renut_xenos_shader_cache with early alpha on.
set -euo pipefail
S=$GITHUB_WORKSPACE
R=$S/out/xenos_recomp/XenosRecomp/XenosRecomp; H=$S/app/thirdparty/reblue-XenosRecomp/XenosRecomp/shader_common.h
D=$RUNNER_TEMP/dump; G=$RUNNER_TEMP/gen; F=$S/out/pc/renut_gpu
gh release download inputs -R "$GITHUB_REPOSITORY" -p shaders.bin -D "$RUNNER_TEMP/in"
python3 "$S/tools/mk9_shaders_import.py" "$RUNNER_TEMP/in/shaders.bin" --out "$D" | tail -3
rm -f "$RUNNER_TEMP/in/shaders.bin"
echo "$(ls "$D" | wc -l) containers"
mkdir -p "$G/early_alpha_hlsl"
echo "pass 1 $(date -u +%T)"
BANJO_HLSL_DUMP_ONLY=1 "$R" "$D" "$G/early_alpha_pass1.cpp" "$H" "$G/early_alpha_hlsl" | tail -8
echo "early alpha $(date -u +%T)"
python3 "$S/tools/renut_early_alpha.py" "$G/early_alpha_hlsl" | tail -3
echo "pass 2 $(date -u +%T)"
BANJO_HLSL_OVERRIDE="$G/early_alpha_hlsl" "$R" "$D" "$G/shader_cache.cpp" "$H" | tail -8
mkdir -p "$F"; mv "$G/shader_cache.cpp" "$F/shader_cache.cpp"
rm -rf "$D" "$G"
ls -la "$F/shader_cache.cpp"; echo "done $(date -u +%T)"
