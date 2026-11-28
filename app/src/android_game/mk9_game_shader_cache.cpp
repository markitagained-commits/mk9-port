// android-port (2026-11-28): Renut's shader cache in the code-free libmain.so comes from the game module the player
// built (MK9_RENUT_SHADER_CACHE_EXTERNAL, renut_engine/gpu/shaders/shader_cache.h). Empty until a module with a cache is
// loaded: layout 0, so Renut's shader library reports the cache as missing instead of reading garbage.
#include "renut_engine/gpu/shaders/shader_cache.h"

#include "android_game/mk9_game_abi.h"
#include "android_game/mk9_game_loader.h"

const Mk9RenutShaderCache &Mk9RenutShaderCacheGet() {
  static Mk9RenutShaderCache cache = [] {
    Mk9RenutShaderCache c{};
    if (const mk9_game_shader_cache *s = mk9::android_game::ShaderCache()) {
      c.entries = static_cast<ShaderCacheEntry *>(s->entries);
      c.entryCount = s->entry_count;
      c.vertexInputs = static_cast<ShaderVertexInput *>(s->vertex_inputs);
      c.literals = static_cast<ShaderLiteral *>(s->literals);
      c.layout = s->layout;
      c.spirv = s->spirv;
      c.spirvCompressedSize = s->spirv_compressed_size;
      c.spirvDecompressedSize = s->spirv_decompressed_size;
    }
    return c;
  }();
  return cache;
}
