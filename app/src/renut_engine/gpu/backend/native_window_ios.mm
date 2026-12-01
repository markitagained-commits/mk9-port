/**
 * @file    gpu/backend/native_window_ios.mm
 * @brief   ios-port (2026-11-30): the game window on iOS.
 *
 * plume's Apple surface is VK_EXT_metal_surface over a CAMetalLayer. SDL owns the UIWindow; SDL_Metal_CreateView adds
 * a CAMetalLayer-backed view to it (one per process, kept for the app's lifetime; iOS keeps the layer across
 * background/foreground, unlike Android's ANativeWindow). UIKit objects are created on the main thread: the render
 * thread asks with dispatch_sync, which the main thread serves from its run loop while SDL pumps events.
 */
#include "renut_engine/gpu/backend/native_window.h"

#include "renut_engine/gpu/log.h"

#include <SDL3/SDL_metal.h>
#include <SDL3/SDL_video.h>

#import <Foundation/Foundation.h>
#import <QuartzCore/CAMetalLayer.h>
#import <UIKit/UIKit.h>

#include <mutex>

namespace renut::gpu {

namespace {

SDL_Window *FindGameSdlWindow() {
  int count = 0;
  SDL_Window **windows = SDL_GetWindows(&count);
  SDL_Window *sdl_window = (windows && count > 0) ? windows[0] : nullptr;
  SDL_free(windows);
  return sdl_window;
}

std::mutex g_view_mutex;
SDL_MetalView g_metal_view = nullptr;
void *g_metal_layer = nullptr;

void CreateMetalViewOnMain(SDL_Window *window) {
  g_metal_view = SDL_Metal_CreateView(window);
  if (!g_metal_view)
    return;
  CAMetalLayer *layer = (__bridge CAMetalLayer *)SDL_Metal_GetLayer(g_metal_view);
  if (!layer)
    return;
  // Swapchain images are written by render passes only; framebufferOnly lets the driver keep them in tile-friendly
  // memory. Pixel-exact layer size (Retina scale) so the swapchain matches the screen.
  layer.framebufferOnly = YES;
  layer.contentsScale = UIScreen.mainScreen.nativeScale;
  layer.opaque = YES;
  g_metal_layer = (__bridge void *)layer;
}

} // namespace

bool GetNativeRenderWindow(plume::RenderWindow &out) {
  SDL_Window *sdl_window = FindGameSdlWindow();
  if (!sdl_window) {
    RGPU_ERROR("No SDL window for the Vulkan surface");
    return false;
  }
  std::lock_guard lock(g_view_mutex);
  if (!g_metal_layer) {
    if ([NSThread isMainThread]) {
      CreateMetalViewOnMain(sdl_window);
    } else {
      dispatch_sync(dispatch_get_main_queue(), ^{
        CreateMetalViewOnMain(sdl_window);
      });
    }
  }
  if (!g_metal_layer) {
    RGPU_ERROR("SDL_Metal_CreateView failed: {}", SDL_GetError());
    return false;
  }
  out.window = sdl_window;
  out.view = g_metal_layer;
  return true;
}

bool GetRenderWindowPixelSize(uint32_t &width, uint32_t &height) {
  SDL_Window *sdl_window = FindGameSdlWindow();
  int w = 0, h = 0;
  if (!sdl_window || !SDL_GetWindowSizeInPixels(sdl_window, &w, &h) || w <= 0 || h <= 0)
    return false;
  width = uint32_t(w);
  height = uint32_t(h);
  return true;
}

// ios-port (build 9): the screen's highest refresh rate (UIScreen.maximumFramesPerSecond: 60 on the XR and the 16e;
// 120 on ProMotion phones, where an app without CADisableMinimumFrameDurationOnPhone still gets 60). Read once.
int IosDisplayMaxFps() {
  static const int fps = [] {
    __block NSInteger v = 60;
    void (^read)(void) = ^{
      v = UIScreen.mainScreen.maximumFramesPerSecond;
    };
    if (NSThread.isMainThread) {
      read();
    } else {
      dispatch_sync(dispatch_get_main_queue(), read);
    }
    return int(v > 0 ? v : 60);
  }();
  return fps;
}

} // namespace renut::gpu
