# Usage: tools/xex_shader_cache.sh <dir of tools/xex_shader_containers.c output>. Writes out/pc/renut_gpu/shader_cache_xex.cpp
# (private: made from the game; cmake/mk9_renut_gpu.cmake links it next to the main cache when it exists).
# vc12: supplement Renut shader cache for the shader containers embedded in the XEX itself (movie YUV shaders etc.),
# built from /tmp/xex_shader_dump with the same steps as shader_cache.sh. The main cache is NOT touched.
set -e
S=${S:-$(cd "$(dirname "$0")/.." && pwd)}
export XENOS_RECOMP_DXC_SERVER=${XENOS_RECOMP_DXC_SERVER:?set it as for the main shader cache}
R=$S/out/xenos_recomp/XenosRecomp/XenosRecomp; D=${1:-/tmp/xex_shader_dump}; G=/tmp/renut_gpu_xex; F=$S/out/pc/renut_gpu
H=$S/app/thirdparty/reblue-XenosRecomp/XenosRecomp/shader_common.h
mkdir -p $G; rm -rf $G/early_alpha_hlsl; mkdir -p $G/early_alpha_hlsl
echo "pass 1 $(date)"
BANJO_HLSL_DUMP_ONLY=1 nice $R $D $G/early_alpha_pass1.cpp $H $G/early_alpha_hlsl
echo "early alpha $(date)"
python3 $S/tools/renut_early_alpha.py $G/early_alpha_hlsl
echo "pass 2 $(date)"
BANJO_HLSL_OVERRIDE=$G/early_alpha_hlsl nice $R $D $G/shader_cache_xex.raw.cpp $H
sed -e 's/g_shaderCacheEntries/g_xexShaderCacheEntries/g' -e 's/g_compressedSpirvCache/g_xexCompressedSpirvCache/g' \
    -e 's/g_spirvCacheCompressedSize/g_xexSpirvCacheCompressedSize/g' -e 's/g_spirvCacheDecompressedSize/g_xexSpirvCacheDecompressedSize/g' \
    -e 's/g_shaderCacheEntryCount/g_xexShaderCacheEntryCount/g' -e "s/g_shaderCacheLayout/g_xexShaderCacheLayout/g" -e "s/g_shaderVertexInputs/g_xexShaderVertexInputs/g" -e "s/g_shaderLiterals/g_xexShaderLiterals/g" \
    -e 's/g_compressedDxilCache/g_xexCompressedDxilCache/g' -e 's/g_dxilCacheCompressedSize/g_xexDxilCacheCompressedSize/g' \
    -e 's/g_dxilCacheDecompressedSize/g_xexDxilCacheDecompressedSize/g' \
    $G/shader_cache_xex.raw.cpp > $F/shader_cache_xex.cpp.part && mv $F/shader_cache_xex.cpp.part $F/shader_cache_xex.cpp
echo "XEX_SHADERS_DONE $(date)"
