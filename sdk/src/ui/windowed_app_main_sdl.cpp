/**
 * @file        ui/windowed_app_main_sdl.cpp
 * @brief       Entry point for windowed applications (SDL3 windowing)
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <algorithm>
#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/platform.h>
#include <rex/ui/windowed_app.h>
#include <rex/ui/windowed_app_context_sdl.h>

#if REX_PLATFORM_WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#endif

#if REX_PLATFORM_ANDROID
// SDL3 on Android: SDLActivity loads the app's shared library and calls SDL_main, which
// SDL_main.h makes of the main() below.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <filesystem>

#include <rex/main_android.h>
#include <rex/system.h>
#endif

#if REX_PLATFORM_IOS
// ios-port (2026-11-30): SDL_main.h turns main() below into SDL_main; SDL's own main() runs UIApplicationMain and
// calls it from the app delegate. The data folder is the app's Documents (visible in the Files app with
// UIFileSharingEnabled + LSSupportsOpeningDocumentsInPlace): mk9.toml, logs, cache, game_root.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <cstdlib>
#include <filesystem>

// The title's launcher (game-file import, settings), run on the main thread before SDL video starts; it may add
// command-line cvars. Weak: a title without one starts straight away.
extern "C" void rex_ios_prelaunch(std::vector<std::string>* extra_args) __attribute__((weak_import));
#endif

namespace {

#if REX_PLATFORM_IOS
void PrepareIosProcess() {
  if (const char* home = std::getenv("HOME"); home && *home) {
    std::error_code ec;
    const std::filesystem::path documents = std::filesystem::path(home) / "Documents";
    std::filesystem::create_directories(documents, ec);
    std::filesystem::current_path(documents, ec);
  }
  SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
  SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
  SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
  // Keep the screen on while playing; the home indicator auto-hides (needs two swipes to leave the game).
  SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "0");
  SDL_SetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR, "2");
  // MFi / Xbox / PlayStation pads come through GameController.framework.
  SDL_SetHint(SDL_HINT_JOYSTICK_MFI, "1");
}
#endif

#if REX_PLATFORM_ANDROID
// android-port: the app's external files folder (/storage/emulated/0/Android/data/<package>/files) is the
// data folder: mk9.toml, logs, saves, caches and game_root (the extracted disc, copied there by the user).
// Visible over USB and in the Files app, no storage permission needed.
void PrepareAndroidProcess() {
  std::filesystem::path data;
  if (const char* external = SDL_GetAndroidExternalStoragePath(); external && *external) {
    data = external;
  } else if (const char* internal = SDL_GetAndroidInternalStoragePath(); internal && *internal) {
    data = internal;
  }
  if (!data.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(data, ec);
    rex::SetAndroidDataFolder(data);
    std::filesystem::current_path(data, ec);
  }
  // Touch is the on-screen pad's: SDL must not also synthesize mouse clicks from fingers (or the reverse).
  SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
  SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
  SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
  // Back is the pad's Back on Android TV remotes and the system gesture otherwise; keep the app running.
  SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
  rex::InitializeAndroidSystemForApplicationContext();
}
#endif

int RunWindowedApp(int argc, char** argv) {
#if REX_PLATFORM_ANDROID
  PrepareAndroidProcess();
#endif
#if REX_PLATFORM_IOS
  PrepareIosProcess();
  std::vector<std::string> ios_args;
  std::vector<char*> ios_argv(argv, argv + argc);
  if (rex_ios_prelaunch) {
    rex_ios_prelaunch(&ios_args);
    for (auto& arg : ios_args) {
      ios_argv.push_back(arg.data());
    }
  }
  ios_argv.push_back(nullptr);
  argc = int(ios_argv.size() - 1);
  argv = ios_argv.data();
#endif
  auto remaining = rex::cvar::Init(argc, argv);
  rex::cvar::ApplyEnvironment();
  rex::InitLoggingEarly();

  int result;
  {
    rex::ui::SDLWindowedAppContext app_context;
    if (!app_context.Initialize()) {
      return EXIT_FAILURE;
    }

#if REX_PLATFORM_WIN32
    // Apartment-threaded COM for shell dialogs.
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
      return EXIT_FAILURE;
    }
#endif

    std::unique_ptr<rex::ui::WindowedApp> app = rex::ui::GetWindowedAppCreator()(app_context);

    // Match remaining positional args to the app's expected options.
    const auto& option_names = app->GetPositionalOptions();
    std::map<std::string, std::string> parsed;
    size_t count = std::min(remaining.size(), option_names.size());
    for (size_t i = 0; i < count; ++i) {
      parsed[option_names[i]] = remaining[i];
    }
    app->SetParsedArguments(std::move(parsed));

    result = app->OnInitialize() ? app_context.RunMainMessageLoop() : EXIT_FAILURE;

    app->InvokeOnDestroy();
  }

#if REX_PLATFORM_WIN32
  CoUninitialize();
#endif

  return result;
}

#if REX_PLATFORM_WIN32
// Convert wide argv from CommandLineToArgvW to UTF-8 for cvar::Init.
std::vector<std::string> WideArgsToUtf8(int argc, wchar_t** wargv) {
  std::vector<std::string> args;
  args.reserve(static_cast<size_t>(argc));
  for (int i = 0; i < argc; ++i) {
    std::wstring wide(wargv[i]);
    if (wide.empty()) {
      args.emplace_back();
      continue;
    }
    int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr,
                                   0, nullptr, nullptr);
    std::string utf8(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), size,
                        nullptr, nullptr);
    args.push_back(std::move(utf8));
  }
  return args;
}
#endif

}  // namespace

#if REX_PLATFORM_WIN32

int WINAPI wWinMain(HINSTANCE hinstance, HINSTANCE hinstance_prev, LPWSTR command_line,
                    int show_cmd) {
  (void)hinstance;
  (void)hinstance_prev;
  (void)command_line;
  (void)show_cmd;

  int wargc = 0;
  wchar_t** wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
  auto utf8_args = WideArgsToUtf8(wargc, wargv);
  LocalFree(wargv);

  std::vector<char*> argv_ptrs;
  argv_ptrs.reserve(utf8_args.size());
  for (auto& s : utf8_args) {
    argv_ptrs.push_back(s.data());
  }
  return RunWindowedApp(static_cast<int>(argv_ptrs.size()), argv_ptrs.data());
}

#else

int main(int argc, char* argv[]) {
  return RunWindowedApp(argc, argv);
}

#endif
