/**
 * @file        rex/input/touch/touch_input_driver.h
 * @brief       Input driver of the on-screen pad (rex/input/touch/touch_controls.h)
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <cstdint>

#include <rex/input/input_driver.h>
#include <rex/ui/window.h>
#include <rex/ui/window_listener.h>

namespace rex::input::touch {

/// A synthetic device (merged into player 1 like the keyboard pad). Fingers come from an SDL event watch (the
/// thread that delivers them, Android: the Java UI thread) when one could be installed, else from the window's touch
/// events. It is enumerated only while the pad is visible, so with a controller connected (touch_controls = auto)
/// the game sees the controller alone. Menus get key events (XamInputGetKeystroke) from its buttons, as from a pad.
class TouchInputDriver final : public InputDriver,
                               public rex::ui::WindowInputListener,
                               public rex::ui::WindowListener {
 public:
  explicit TouchInputDriver(rex::ui::Window* window, size_t window_z_order);
  ~TouchInputDriver() override;

  X_STATUS Setup() override;
  void EnumerateDevices(std::vector<DeviceInfo>& out) override;
  X_RESULT GetDeviceState(DeviceId id, X_INPUT_STATE* out_state) override;
  X_RESULT GetDeviceCapabilities(DeviceId id, uint32_t flags, X_INPUT_CAPABILITIES* out_caps) override;
  X_RESULT SetDeviceVibration(DeviceId id, X_INPUT_VIBRATION* vibration) override;
  X_RESULT GetDeviceKeystroke(DeviceId id, uint32_t flags, X_INPUT_KEYSTROKE* out_keystroke) override;
  void OnWindowAvailable(rex::ui::Window* window) override;

  // WindowInputListener
  void OnTouchEvent(rex::ui::TouchEvent& e) override;
  // WindowListener
  void OnClosing(rex::ui::UIEvent& e) override;
  void OnLostFocus(rex::ui::UISetupEvent& e) override;
  void OnResize(rex::ui::UISetupEvent& e) override;

 private:
  void Detach();
  void UpdatePhysicalPads();
  void UpdateLayout();
    rex::ui::Window* attached_window_ = nullptr;
  bool watch_installed_ = false;
  // Key events for menus: the buttons (and triggers as bits 16/17) last reported, and the key repeat.
  uint32_t key_reported_ = 0;
  int key_repeat_bit_ = -1;
  uint32_t key_repeat_time_ = 0;
  bool key_repeating_ = false;
};

}  // namespace rex::input::touch
