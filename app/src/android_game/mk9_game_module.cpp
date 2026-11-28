// android-port (2026-11-28): libmk9game.so's entry (docs/android-game-module.md). Compiled only in the game module's
// build, next to the code generated from the player's default.xex (and Renut's shader cache translated from their
// disc, when there is one). Never part of the APK.
#include "generated/default/mk9_init.h"

#include "android_game/mk9_game_abi.h"

#if MK9_GAME_SHADER_CACHE
#include "renut_engine/gpu/shaders/shader_cache.h"
#endif

#ifndef MK9_GAME_ABI_ID
#error "MK9_GAME_ABI_ID (tools/android_game_abi.py abi-id) must be defined"
#endif
#ifndef MK9_GAME_XEX_SHA256
#error "MK9_GAME_XEX_SHA256 (sha256 of the default.xex the code was generated from) must be defined"
#endif
#ifndef MK9_PORT_COMMIT
#define MK9_PORT_COMMIT "unknown"
#endif
#ifndef MK9_GAME_BUILD_INFO
#define MK9_GAME_BUILD_INFO ""
#endif

// tools/android_game_abi.py game-hooks (from app/android/game_abi_hooks.txt).
extern "C" {
extern mk9_game_hook mk9_game_hooks[];
extern const uint32_t mk9_game_hook_count;
void mk9_game_hooks_init(void);
}

namespace {

constexpr uint32_t kFlags =
#if defined(REX_CARD) && !defined(REX_STORE_CARDS_OFF)
    MK9_GAME_FLAG_STORE_CARDS |
#endif
#if MK9_GAME_SHADER_CACHE
    MK9_GAME_FLAG_SHADER_CACHE |
#endif
    0u;

#if MK9_GAME_SHADER_CACHE
const mk9_game_shader_cache kShaderCache = {
    g_shaderCacheLayout, 0, g_shaderCacheEntries, g_shaderCacheEntryCount, g_shaderVertexInputs, g_shaderLiterals,
    g_compressedSpirvCache, g_spirvCacheCompressedSize, g_spirvCacheDecompressedSize,
};
#endif

mk9_game_module MakeModule() {
  static_assert(sizeof(mk9_game_func) == sizeof(PPCFuncMapping), "PPCFuncMapping layout changed");
  mk9_game_hooks_init();
  mk9_game_module m{};
  m.abi_version = MK9_GAME_ABI_VERSION;
  m.struct_size = sizeof(mk9_game_module);
  m.abi_id = MK9_GAME_ABI_ID;
  m.port_commit = MK9_PORT_COMMIT;
  m.xex_sha256 = MK9_GAME_XEX_SHA256;
  m.build_info = MK9_GAME_BUILD_INFO;
  m.flags = kFlags;
  m.code_base = PPCImageConfig.code_base;
  m.code_size = PPCImageConfig.code_size;
  m.image_base = PPCImageConfig.image_base;
  m.image_size = PPCImageConfig.image_size;
  m.rexcrt_heap = PPCImageConfig.rexcrt_heap ? 1 : 0;
  const auto& f = PPCImageConfig.codegen_flags;
  m.codegen_flags = {f.skip_lr, f.ctr_as_local, f.xer_as_local, f.reserved_as_local, f.skip_msr, f.cr_as_local,
                     f.non_argument_as_local, f.non_volatile_as_local};
  m.funcs = reinterpret_cast<const mk9_game_func*>(PPCImageConfig.func_mappings);
  m.hooks = mk9_game_hooks;
  m.hook_count = mk9_game_hook_count;
#if MK9_GAME_SHADER_CACHE
  m.shader_cache = &kShaderCache;
#endif
  return m;
}

}  // namespace

extern "C" __attribute__((visibility("default"), used)) const mk9_game_module* mk9game_get_module(void) {
  static const mk9_game_module module = MakeModule();
  return &module;
}
