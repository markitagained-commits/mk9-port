/**
 * @file        rex/input/touch/touch_controls.h
 * @brief       On-screen Xbox 360 pad for touch screens (Android): floating stick, fighting-game buttons, multitouch
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * android-port. The pad is a synthetic input device (TouchInputDriver) that the input system merges into player 1
 * with every other synthetic device, so the game reads it through the same XamInputGetState / XamInputGetKeystroke
 * path a real pad feeds (InputSystem::GetState -> TouchInputDriver::GetDeviceState -> Snapshot()).
 *
 * Latency: on SDL builds the fingers are fed from an SDL event watch, i.e. on the thread that delivers the touch
 * (Android: the Java UI thread, right inside onTouch), not when the game's UI thread pumps the queue. Feeding a
 * finger is a fixed-size array update under a mutex: no allocation per event. The XInput state is computed when
 * the game polls, so a touch is seen by the first poll after it, with no smoothing.
 *
 * Coordinates: everything here is in window PHYSICAL pixels (what SDL's fingers map to). The overlay draws in
 * ImGui's logical space and converts with DrawScale().
 *
 * Default layout (fighting games, MK9 360 mapping), placed inside the window's safe area (display cut-out,
 * system-gesture insets):
 *   - floating stick: a finger landing anywhere on the left `zone` (45 %) of the screen spawns the stick under it;
 *     8-way with a dead zone and wider diagonals, output as BOTH the left stick and the d-pad; the base follows a
 *     finger dragged past its rim so reversing is quick; lifting re-centres.
 *   - face buttons in the Xbox diamond (Y top, X left, B right, A bottom) = MK9 BP / FP / BK / FK, block (RT) big,
 *     RB Throw / LB Tag / LT Flip Stance smaller, LT+RT (X-ray) small, Back / Start small at the top centre
 *     (vc10: each fighting button's Xbox input from touch_map_*; d-pad / stick / both from touch_controls_movement).
 *   - fingers slide: a finger dragged from a button onto another releases the first and presses the next.
 *
 * Layout file: touch_layout.toml in the data folder replaces the built-in layout (see SaveLayout for the format).
 */

#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include <rex/input/input.h>

namespace rex::input::touch {

enum class ControlKind : uint8_t { kStick, kDpad, kButton, kSequence, kFlip, kFloatStick };
enum class HAnchor : uint8_t { kLeft, kRight, kCenter };

/// One frame of a sequence: what is held, for how long.
struct SequenceStep {
  uint16_t buttons = 0;   // X_INPUT_GAMEPAD_* (directions given as F/B are resolved at play time)
  uint8_t triggers = 0;   // bit 0 LT, bit 1 RT
  int8_t forward = 0;     // +1 forward, -1 back, 0 none (mapped onto DPAD_LEFT/RIGHT by the facing)
  uint16_t ms = 50;       // hold time
};

/// One control as the overlay draws it, in window physical pixels.
struct DrawItem {
  ControlKind kind;
  const char* label;      // points into the layout (stable until LoadLayout)
  const char* sublabel;   // second line ("FP"), may be empty
  uint32_t accent;        // 0xRRGGBB tint of the label, 0 = white
  float x, y, radius;     // centre and radius (floating stick: the base, where it is drawn)
  float knob_x, knob_y;   // stick: the knob
  bool pressed;
  bool idle;              // floating stick with no finger: drawn faint at its resting place
  uint16_t dpad_bits;     // directions held (stick / d-pad)
};

constexpr size_t kMaxControls = 32;
constexpr size_t kMaxFingers = 10;

struct DrawList {
  std::array<DrawItem, kMaxControls> items;
  size_t count = 0;
};

/// touch_controls is not "off" (the overlay is only created then, so PC builds pay nothing for it).
bool TouchControlsEnabled();

class TouchControls {
 public:
  static TouchControls& Get();

  /// Feeds one finger event (window physical pixels). action: rex::ui::TouchEvent::Action as int.
  /// True when the finger belongs to the pad. Allocation-free; calls the haptic hook outside the lock.
  bool HandleTouch(uint32_t pointer_id, int action, float x, float y);
  /// The finger is currently held by the pad.
  bool OwnsPointer(uint32_t pointer_id);
  /// Lifts every finger and stops sequences (focus lost, controller connected, app paused).
  void ReleaseAll();

  /// The pad's state now (sequences advance by the clock); neutral while hidden.
  X_INPUT_GAMEPAD Snapshot();

  bool Visible();
  void SetPhysicalPadCount(int count);

  /// Window size in physical pixels and the safe-area insets (cut-out, gesture bars) in physical pixels.
  void Layout(float width, float height, float inset_left = 0, float inset_top = 0, float inset_right = 0,
              float inset_bottom = 0);
  bool HasLayout();
  float LayoutWidth();
  void DrawItems(DrawList& out);
  float Opacity() const;

  /// android-port (vc10): the built-in layout rebuilt from the cvars as they are now (touch_map_*, movement).
  void ResetToDefaultLayout();
  bool LoadLayout(const std::filesystem::path& path, std::string* error = nullptr);
  bool SaveLayout(const std::filesystem::path& path) const;

  /// Called on every new press (the platform's haptic tick). Set once at startup.
  void SetPressFeedback(std::function<void()> feedback);

 private:
  TouchControls();

  struct Control {
    ControlKind kind = ControlKind::kButton;
    std::string label;
    std::string sublabel;
    uint32_t accent = 0;
    uint16_t buttons = 0;
    uint8_t triggers = 0;
    std::vector<SequenceStep> sequence;
    HAnchor side = HAnchor::kLeft;
    bool bottom = false;   // y measured up from the bottom edge (else down from the top)
    // Fractions of the window height: x from the side edge (or signed from the centre), y from the top or bottom
    // edge, r radius. Floating stick: x/y = resting place, r = base radius, zone = fraction of the WIDTH it owns.
    float nx = 0, ny = 0, nr = 0.07f;
    float zone = 0.45f;
    float x = 0, y = 0, r = 0;  // pixels after Layout()
    float zone_right = 0;       // pixels
  };
  struct Finger {
    bool used = false;
    uint32_t id = 0;
    int control = -1;
    float x = 0, y = 0;
    float cx = 0, cy = 0;  // floating stick: the base centre (spawn point, dragged along past the rim)
    int sector = -1;       // stick / d-pad: the 8-way sector held (-1 neutral)
  };
  struct Playing {
    const Control* control;
    std::chrono::steady_clock::time_point start;
    int facing;
  };

  static std::vector<Control> DefaultLayout();
  int HitTest(float x, float y) const;
  int ButtonAt(float x, float y) const;
  void RecomputeLocked();
  bool VisibleLocked() const;
  bool PressedLocked(int control);
  Finger* FindFinger(uint32_t id);
  void UpdateStickLocked(Finger& f);
  void ClearFingersLocked();

  mutable std::mutex mutex_;
  std::vector<Control> controls_;
  std::array<Finger, kMaxFingers> fingers_{};
  std::vector<Playing> playing_;
  int facing_ = 1;  // +1: forward is right
  float width_ = 0, height_ = 0;
  float inset_l_ = 0, inset_t_ = 0, inset_r_ = 0, inset_b_ = 0;
  float applied_scale_ = 0;
  int physical_pads_ = 0;
  std::function<void()> feedback_;
};

}  // namespace rex::input::touch
