/*
 * android-port (2026-11-28): the C ABI between libmain.so (the public, code-free runtime in the APK) and
 * libmk9game.so (the game code recompiled from the player's own default.xex, built in the player's own private
 * GitHub repository or on their PC, never distributed). docs/android-game-module.md.
 *
 * libmain.so dlopens libmk9game.so from the app's private files folder at start, calls mk9game_get_module() and
 * checks the answer before it uses anything in it:
 *   - abi_version / struct_size: this header.
 *   - abi_id: a hash of everything the two libraries must agree on beyond this header (the SDK's public headers the
 *     generated code is compiled against, the codegen templates and options, the list of hooks below, this header):
 *     tools/android_game_abi.py abi-id. A libmk9game.so built from another tree whose abi_id differs is refused
 *     and the app offers to rebuild it.
 *   - xex_sha256: the default.xex it was generated from; must equal the player's game_root/default.xex.
 *
 * Everything crossing this boundary is plain C: guest addresses and host function pointers. The generated code
 * still calls into the runtime by its C++ symbols (kernel exports, the function table): libmk9game.so names
 * libmain.so as DT_NEEDED and the dynamic linker binds those at load. That part is why abi_id exists.
 *
 * Hooks. In the one-binary build an app-side REX_HOOK_RAW(sub_X) replaced the generated weak sub_X at static link
 * time. Across two libraries that is done with slots instead of symbol interposition (which the dynamic linker's
 * search order would not give us): libmk9game.so defines a strong sub_X for every hooked address listed in
 * app/android/game_abi_hooks.txt that jumps through *slot; the loader stores libmain.so's hook in the slot. The
 * original body (__imp__sub_X) comes back in `original` for the hooks that call it.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MK9_GAME_ABI_VERSION 1u
#define MK9_GAME_ENTRY_SYMBOL "mk9game_get_module"

/* void f(PPCContext& ctx, uint8_t* base): two pointers in the AAPCS64 calling convention. */
typedef void (*mk9_ppc_func)(void* ctx, uint8_t* base);

/* The same layout as the SDK's PPCFuncMapping (size_t guest; PPCFunc* host), terminated by {0, NULL}. */
typedef struct mk9_game_func {
  size_t guest;
  mk9_ppc_func host;
} mk9_game_func;

/* One hooked guest function (one line of app/android/game_abi_hooks.txt). */
typedef struct mk9_game_hook {
  uint32_t guest;            /* guest address */
  uint32_t reserved;
  mk9_ppc_func original;     /* __imp__sub_X, or NULL when this codegen has no function there */
  mk9_ppc_func* slot;        /* what sub_X jumps through; initially `original` */
} mk9_game_hook;

/* Codegen options (rex::PPCCodegenFlags), one byte each, in that struct's order. */
typedef struct mk9_game_codegen_flags {
  uint8_t skip_lr, ctr_as_local, xer_as_local, reserved_as_local, skip_msr, cr_as_local, non_argument_as_local,
      non_volatile_as_local;
} mk9_game_codegen_flags;

/* Renut's translated shader cache (gpu/shaders/shader_cache.h), built from the player's disc. Pointers are to the
 * types there; NULL entries when the module was built without a cache. */
typedef struct mk9_game_shader_cache {
  uint32_t layout;
  uint32_t reserved;
  void* entries;              /* ShaderCacheEntry[] */
  size_t entry_count;
  void* vertex_inputs;        /* ShaderVertexInput[] */
  void* literals;             /* ShaderLiteral[] */
  const uint8_t* spirv;       /* zstd-compressed smol-v */
  size_t spirv_compressed_size;
  size_t spirv_decompressed_size;
} mk9_game_shader_cache;

#define MK9_GAME_FLAG_STORE_CARDS 1u   /* the generated code marks the store cards (REX_CARD) */
#define MK9_GAME_FLAG_SHADER_CACHE 2u  /* shader_cache is filled */

typedef struct mk9_game_module {
  uint32_t abi_version;       /* MK9_GAME_ABI_VERSION */
  uint32_t struct_size;       /* sizeof(mk9_game_module) */
  const char* abi_id;         /* hex, tools/android_game_abi.py abi-id */
  const char* port_commit;    /* the mk9-port commit it was built from (information) */
  const char* xex_sha256;     /* hex, lower case */
  const char* build_info;     /* free text: compiler, flavour, date */
  uint32_t flags;             /* MK9_GAME_FLAG_* */
  uint32_t code_base, code_size, image_base, image_size;
  uint8_t rexcrt_heap;
  uint8_t reserved[3];
  mk9_game_codegen_flags codegen_flags;
  const mk9_game_func* funcs; /* every recompiled function (PPCFuncMappings) */
  const mk9_game_hook* hooks;
  uint32_t hook_count;
  uint32_t reserved2;
  const mk9_game_shader_cache* shader_cache;
} mk9_game_module;

typedef const mk9_game_module* (*mk9_game_get_module_fn)(void);

#ifdef __cplusplus
}
#endif
