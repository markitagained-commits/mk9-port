// android-port (2026-11-28): libmain.so loads the game module (docs/android-game-module.md).
//
// libmain.so is the public, code-free runtime: it holds no code generated from default.xex and no data from the disc.
// The game's recompiled code (and Renut's translated shaders) are in libmk9game.so, which the player builds from their
// own default.xex (in their own private GitHub repository through the launcher's "Build my game", or on a PC) and the
// launcher installs into the app's private files folder.
//
// Loading from the app's private folder. SELinux lets untrusted apps map app_data_file executable (`execute`); only
// execve() of such files is refused since targetSdk 29 (`execute_no_trans`, the W^X change). The app's linker namespace
// permits /data. So a plain dlopen() of an absolute path under getFilesDir() works on API 29-35. The launcher still
// makes the file read-only before it starts the game: Android 14+ requires that for dynamically loaded DEX, Android 15
// logs a warning for a writable file given to System.load(), and Android 17 refuses one for targetSdk 37 apps. If
// dlopen() refuses the path, android_dlopen_ext() with ANDROID_DLEXT_USE_LIBRARY_FD on the opened file is tried.
#include "android_game/mk9_game_loader.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>

#include <android/dlext.h>
#include <android/log.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

#include <fmt/format.h>

#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "android_game/mk9_game_abi.h"

#ifndef MK9_GAME_ABI_ID
#define MK9_GAME_ABI_ID "unknown"
#endif

// Written by tools/android_game_abi.py scan-main from libmain.so's own objects just before its link.
extern "C" {
struct mk9_main_hook {
  uint32_t guest;
  mk9_ppc_func fn;
};
struct mk9_main_import {
  uint32_t guest;
  uint32_t original;
};
extern const mk9_main_hook mk9_main_hooks[];
extern const size_t mk9_main_hook_count;
extern const mk9_main_import mk9_main_imports[];
extern const size_t mk9_main_import_count;
extern mk9_ppc_func mk9_main_import_slots[];
// renut_engine/sa2_compat/sa2_compat.cpp (const for the renderer, which reads it after the load).
extern bool g_banjo_store_cards;
}

namespace {

const mk9_game_module* g_module = nullptr;
std::string g_describe;

// A call from libmain.so into game code this module does not have.
void MissingGameFunction(void*, uint8_t*) {
  REXLOG_ERROR("android_game: libmain.so called a guest function libmk9game.so does not have");
  std::abort();
}

void* OpenModule(const char* path, std::string& error) {
  if (void* h = dlopen(path, RTLD_NOW | RTLD_LOCAL)) {
    return h;
  }
  const char* first = dlerror();
  error = first ? first : "dlopen failed";
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    error += fmt::format("; open: {}", std::strerror(errno));
    return nullptr;
  }
  android_dlextinfo info{};
  info.flags = ANDROID_DLEXT_USE_LIBRARY_FD;
  info.library_fd = fd;
  void* h = android_dlopen_ext(path, RTLD_NOW | RTLD_LOCAL, &info);
  if (!h) {
    const char* second = dlerror();
    error += fmt::format("; android_dlopen_ext(fd): {}", second ? second : "failed");
  }
  close(fd);
  return h;
}

}  // namespace

namespace mk9::android_game {

const char* AbiId() { return MK9_GAME_ABI_ID; }
bool StoreCards() { return g_module && (g_module->flags & MK9_GAME_FLAG_STORE_CARDS); }
const char* Describe() { return g_describe.c_str(); }

const mk9_game_shader_cache* ShaderCache() {
  return g_module && (g_module->flags & MK9_GAME_FLAG_SHADER_CACHE) ? g_module->shader_cache : nullptr;
}

bool Load(rex::PPCImageInfo& out, std::string& error) {
  const char* path = std::getenv("MK9_GAME_MODULE");
  if (!path || !*path) {
    error = "No game module. Build it from your own disc in the launcher (Build my game) or import one.";
    return false;
  }
  std::string open_error;
  void* handle = OpenModule(path, open_error);
  if (!handle) {
    error = fmt::format("The game module could not be loaded: {}", open_error);
    return false;
  }
  auto get = reinterpret_cast<mk9_game_get_module_fn>(dlsym(handle, MK9_GAME_ENTRY_SYMBOL));
  const mk9_game_module* m = get ? get() : nullptr;
  if (!m) {
    error = "This file is not a game module (no " MK9_GAME_ENTRY_SYMBOL ").";
    return false;
  }
  if (m->abi_version != MK9_GAME_ABI_VERSION || m->struct_size < sizeof(mk9_game_module)) {
    error = fmt::format("Game module ABI {} (size {}), this app needs {}: rebuild the game module.", m->abi_version,
                        m->struct_size, MK9_GAME_ABI_VERSION);
    return false;
  }
  if (!m->abi_id || std::strcmp(m->abi_id, MK9_GAME_ABI_ID) != 0) {
    error = fmt::format("The game module was built for another version of the app (ABI id {}, this app {}): "
                        "rebuild it.", m->abi_id ? m->abi_id : "?", MK9_GAME_ABI_ID);
    return false;
  }
  const char* want_xex = std::getenv("MK9_GAME_XEX_SHA256");
  if (want_xex && *want_xex && (!m->xex_sha256 || strcasecmp(m->xex_sha256, want_xex) != 0)) {
    error = fmt::format("The game module was built from another default.xex (sha256 {}) than the one in your "
                        "game files ({}): rebuild it.", m->xex_sha256 ? m->xex_sha256 : "?", want_xex);
    return false;
  }

  // Hooks: libmain.so's hook goes into the module's slot for that address.
  std::unordered_map<uint32_t, mk9_ppc_func> main_hooks;
  for (size_t i = 0; i < mk9_main_hook_count; ++i) {
    main_hooks.emplace(mk9_main_hooks[i].guest, mk9_main_hooks[i].fn);
  }
  std::unordered_map<uint32_t, const mk9_game_hook*> game_hooks;
  for (uint32_t i = 0; i < m->hook_count; ++i) {
    game_hooks.emplace(m->hooks[i].guest, &m->hooks[i]);
  }
  for (const auto& [guest, fn] : main_hooks) {
    auto it = game_hooks.find(guest);
    if (it == game_hooks.end()) {
      error = fmt::format("The game module has no slot for hook sub_{:08X}: rebuild it.", guest);
      return false;
    }
    *it->second->slot = fn;
  }
  std::unordered_map<uint32_t, mk9_ppc_func> funcs;
  for (const mk9_game_func* f = m->funcs; f && f->guest; ++f) {
    funcs.emplace(static_cast<uint32_t>(f->guest), f->host);
  }
  // Calls from libmain.so into the game: __imp__sub_X is the body (the module's `original` when X has a slot, else
  // the function table's entry, which for an unhooked function is its body); sub_X is what the game itself would call
  // (our hook when we have one).
  size_t missing = 0;
  for (size_t i = 0; i < mk9_main_import_count; ++i) {
    const auto& imp = mk9_main_imports[i];
    mk9_ppc_func target = nullptr;
    if (!imp.original) {
      if (auto h = main_hooks.find(imp.guest); h != main_hooks.end()) target = h->second;
    }
    if (!target) {
      if (auto g = game_hooks.find(imp.guest); g != game_hooks.end()) {
        target = imp.original ? g->second->original : *g->second->slot;
      }
    }
    if (!target) {
      if (auto f = funcs.find(imp.guest); f != funcs.end()) target = f->second;
    }
    if (!target) {
      ++missing;
      __android_log_print(ANDROID_LOG_WARN, "mk9", "android_game: %ssub_%08X is not in the game module",
                          imp.original ? "__imp__" : "", imp.guest);
      target = MissingGameFunction;
    }
    mk9_main_import_slots[i] = target;
  }

  out.code_base = m->code_base;
  out.code_size = m->code_size;
  out.image_base = m->image_base;
  out.image_size = m->image_size;
  // mk9_game_func has PPCFuncMapping's layout (size_t, function pointer).
  static_assert(sizeof(mk9_game_func) == sizeof(PPCFuncMapping));
  out.func_mappings = reinterpret_cast<const PPCFuncMapping*>(m->funcs);
  out.rexcrt_heap = m->rexcrt_heap != 0;
  out.register_modules = nullptr;
  const auto& cf = m->codegen_flags;
  out.codegen_flags = {cf.skip_lr != 0,  cf.ctr_as_local != 0, cf.xer_as_local != 0,
                       cf.reserved_as_local != 0, cf.skip_msr != 0, cf.cr_as_local != 0,
                       cf.non_argument_as_local != 0, cf.non_volatile_as_local != 0};
  g_module = m;
  g_banjo_store_cards = (m->flags & MK9_GAME_FLAG_STORE_CARDS) != 0;
  g_describe = fmt::format("game module {} (xex {}, built from {}; {}; {} hooks bound, {} calls, {} missing{})", path,
                           m->xex_sha256 ? m->xex_sha256 : "?", m->port_commit ? m->port_commit : "?",
                           m->build_info ? m->build_info : "", main_hooks.size(), mk9_main_import_count, missing,
                           (m->flags & MK9_GAME_FLAG_SHADER_CACHE) ? ", shader cache" : ", NO shader cache");
  // Before the runtime's log exists (ReXApp sets it up later): logcat. Mk9App logs it again once logging is up.
  __android_log_print(ANDROID_LOG_INFO, "mk9", "android_game: %s", g_describe.c_str());
  return true;
}

}  // namespace mk9::android_game
