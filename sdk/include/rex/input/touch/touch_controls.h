/**
 * @file        rex/input/touch/touch_controls.h
 * @brief       On-screen Xbox 360 pad for touch screens (Android): layout, multitouch, macros, move sequences
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * android-port (2026-11-28). The pad is a synthetic input device (TouchInputDriver) that the input system merges
 * into player 1 with every other synthetic device, as the keyboard pad is, so the game reads it through the same
 * XInput state path the SDL gamepad feeds. Latency: SDL delivers fingers on its event thread; this class only stores
 * them, and the XInput state is computed when the game polls (GetDeviceState), so a touch is seen by the first poll
 * after it, with no smoothing and no debounce.
 *
 * Controls (layout: built-in default, or touch_layout.toml in the data folder; see docs/android.md "Touch layout"):
 *   stick     8-way analog left stick (dead zone touch_controls_stick_deadzone), keeps its finger until lifted
 *   dpad      8-way d-pad (diagonals), keeps its finger until lifted
 *   button    one or more pad buttons and triggers pressed together (macro: "LT+RT", "LB+B", ...)
 *   sequence  one tap plays a timed input list (direction motions + buttons): special moves
 *   flip      toggles which side "forward" is for sequences (F/B), for when the fighter changes sides
 * Fingers slide: a finger dragged from one button/macro onto another releases the first and presses the next.
 * Haptics: every new press calls the feedback hook (Android: a short vibration through the activity).
 */

#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <rex/input/input.h>

namespace rex::input::touch {

enum class ControlKind : uint8_t { kStick, kDpad, kButton, kSequence, kFlip };

/// One frame of a sequence: what is held, for how long.
struct SequenceStep {
  uint16_t buttons = 0;   // X_INPUT_GAMEPAD_* (directions given as F/B are resolved at play time)
  uint8_t triggers = 0;   // bit 0 LT, bit 1 RT
  int8_t forward = 0;     // +1 forward, -1 back, 0 none (mapped onto DPAD_LEFT/RIGHT by the facing)
  uint16_t ms = 50;       // hold time
};

/// One control of the layout as the overlay draws it, in window pixels.
struct DrawItem {
  ControlKind kind;
  std::string label;
  float x, y, radius;     // centre and radius
  float knob_x, knob_y;   // stick: the knob (the finger, clamped to the ring)
  bool pressed;
  uint16_t dpad_bits;     // d-pad: the directions held
};

/// touch_controls is not "off" (the overlay is only created then, so PC builds pay nothing for it).
bool TouchControlsEnabled();

class TouchControls {
 public:
  static TouchControls& Get();

  /// Feeds one finger event (window pixels). action: rex::ui::TouchEvent::Action as int. True when on a control.
  bool HandleTouch(uint32_t pointer_id, int action, float x, float y);
  /// Lifts every finger and stops sequences (focus lost, controller connected, app paused).
  void ReleaseAll();

  /// The pad's state now (sequences advance by the clock); neutral while hidden.
  X_INPUT_GAMEPAD Snapshot();

  bool Visible();
  void SetPhysicalPadCount(int count);

  void Layout(float width, float height);
  std::vector<DrawItem> DrawItems();
  float Opacity() const;

  /// Layout file: loads `path` (TOML) if it exists, replacing the default layout. False with a message on errors
  /// (the default layout stays). Save writes the current layout (for the layout editor), atomically.
  bool LoadLayout(const std::filesystem::path& path, std::string* error = nullptr);
  bool SaveLayout(const std::filesystem::path& path) const;

  /// Called on every new press (the platform's haptic tick). Set once at startup.
  void SetPressFeedback(std::function<void()> feedback);

 private:
  TouchControls();

  struct Control {
    ControlKind kind = ControlKind::kButton;
    std::string label;
    uint16_t buttons = 0;
    uint8_t triggers = 0;
    std::vector<SequenceStep> sequence;
    bool right_side = false;
    float nx = 0, ny = 0, nr = 0.07f;   // centre (fractions of the height from the side edge / the top), radius
    float x = 0, y = 0, r = 0;          // pixels after Layout()
  };
  struct Finger {
    int control = -1;
    float x = 0, y = 0;
  };
  struct Playing {
    const Control* control;
    std::chrono::steady_clock::time_point start;
    int facing;
  };

  static std::vector<Control> DefaultLayout();
  int HitTest(float x, float y) const;
  void RecomputeLocked();
  bool VisibleLocked() const;
  void PressedLocked(int control);

  mutable std::mutex mutex_;
  std::vector<Control> controls_;
  std::unordered_map<uint32_t, Finger> fingers_;
  std::vector<Playing> playing_;
  int facing_ = 1;  // +1: forward is right
  float width_ = 0, height_ = 0;
  float applied_scale_ = 0;
  int physical_pads_ = 0;
  std::function<void()> feedback_;
};

}  // namespace rex::input::touch
