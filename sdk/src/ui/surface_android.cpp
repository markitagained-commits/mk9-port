/**
 * @file        ui/surface_android.cpp
 * @brief       ANativeWindow surface size
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <android/native_window.h>

#include <SDL3/SDL.h>

#include <rex/ui/surface_android.h>

namespace rex {
namespace ui {

bool AndroidNativeWindowSurface::GetSizeImpl(uint32_t& width_out, uint32_t& height_out) const {
  // The ANativeWindow's buffer size is what the swapchain gets; SDL's pixel size is the fallback.
  int w = window_ ? ANativeWindow_getWidth(window_) : 0;
  int h = window_ ? ANativeWindow_getHeight(window_) : 0;
  if ((w <= 0 || h <= 0) && sdl_window_) {
    if (!SDL_GetWindowSizeInPixels(sdl_window_, &w, &h)) {
      return false;
    }
  }
  if (w <= 0 || h <= 0) {
    return false;
  }
  width_out = uint32_t(w);
  height_out = uint32_t(h);
  return true;
}

}  // namespace ui
}  // namespace rex
