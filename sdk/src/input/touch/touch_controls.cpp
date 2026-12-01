/**
 * @file        input/touch/touch_controls.cpp
 * @brief       On-screen Xbox 360 pad: floating stick, layout, hit testing, multitouch, macros, XInput state
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/input/touch/touch_controls.h>

#include "touch_geometry.h"
#include "touch_layout.h"  // ios-port (build 9): the built-in layout's numbers and placement math

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string_view>
#include <system_error>

#include <toml++/toml.hpp>

#include <rex/cvar.h>
#include <rex/platform.h>

REXCVAR_DEFINE_STRING(touch_controls, REX_PLATFORM_ANDROID ? "auto" : "off", "Input",
                      "On-screen pad for touch screens: auto (shown while no controller is connected), on, off");
REXCVAR_DEFINE_INT32(touch_controls_opacity, 45, "Input",
                     "On-screen pad opacity in percent (pressed controls are drawn brighter)")
    .range(5, 100);
REXCVAR_DEFINE_INT32(touch_controls_scale, 100, "Input", "On-screen pad size in percent of its layout")
    .range(50, 200);
REXCVAR_DEFINE_INT32(touch_controls_stick_deadzone, 15, "Input",
                     "On-screen stick dead zone in percent of its radius")
    .range(0, 60);
REXCVAR_DEFINE_INT32(touch_controls_diagonal_bias, 6, "Input",
                     "On-screen stick: degrees added to each diagonal sector (taken from the straight ones), so "
                     "down-forward / down-back are easier to hold")
    .range(0, 20);
REXCVAR_DEFINE_BOOL(touch_controls_haptics, true, "Input", "A short vibration on every on-screen press");
// android-port (tester vc10): the movement control, and which Xbox 360 input each fighting button sends.
REXCVAR_DEFINE_STRING(touch_controls_movement, "joystick", "Input",
                      "On-screen movement: joystick (floating stick on the left), dpad (fixed 8-way d-pad), both");
// MK9's own Xbox 360 default (the game's manual / move-list docs; see BUILD_NOTES vc10): X FP, Y BP, A FK, B BK,
// RT Block, RB Throw, LB Tag, LT Flip Stance, LT+RT X-Ray. Change one only after changing the same action in the game's
// own controller setup. Values: A B X Y LB RB LT RT, or a combination with + ("LT+RT").
REXCVAR_DEFINE_STRING(touch_map_fp, "X", "Input", "On-screen FP (front punch) button sends this Xbox input");
REXCVAR_DEFINE_STRING(touch_map_bp, "Y", "Input", "On-screen BP (back punch) button sends this Xbox input");
REXCVAR_DEFINE_STRING(touch_map_fk, "A", "Input", "On-screen FK (front kick) button sends this Xbox input");
REXCVAR_DEFINE_STRING(touch_map_bk, "B", "Input", "On-screen BK (back kick) button sends this Xbox input");
REXCVAR_DEFINE_STRING(touch_map_block, "RT", "Input", "On-screen BLOCK button sends this Xbox input");
REXCVAR_DEFINE_STRING(touch_map_throw, "RB", "Input", "On-screen THROW button sends this Xbox input");
REXCVAR_DEFINE_STRING(touch_map_tag, "LB", "Input", "On-screen TAG button sends this Xbox input");
REXCVAR_DEFINE_STRING(touch_map_flip, "LT", "Input", "On-screen FLIP (flip stance) button sends this Xbox input");
REXCVAR_DEFINE_STRING(touch_map_xray, "LT+RT", "Input", "On-screen X-RAY button sends this Xbox input");

namespace rex::input::touch {

namespace {
// rex::ui::TouchEvent::Action values.
constexpr int kActionDown = 0;
constexpr int kActionUp = 1;
constexpr int kActionCancel = 2;
constexpr int kActionMove = 3;

constexpr uint8_t kLT = 1, kRT = 2;

struct Token {
  std::string_view name;
  uint16_t buttons;
  uint8_t triggers;
  int8_t forward;
};
// FWD / AWAY are directions relative to the fighter's facing (the flip control), for sequences.
constexpr Token kTokens[] = {
    {"A", X_INPUT_GAMEPAD_A, 0, 0},
    {"B", X_INPUT_GAMEPAD_B, 0, 0},
    {"X", X_INPUT_GAMEPAD_X, 0, 0},
    {"Y", X_INPUT_GAMEPAD_Y, 0, 0},
    {"LB", X_INPUT_GAMEPAD_LEFT_SHOULDER, 0, 0},
    {"RB", X_INPUT_GAMEPAD_RIGHT_SHOULDER, 0, 0},
    {"LT", 0, kLT, 0},
    {"RT", 0, kRT, 0},
    {"LS", X_INPUT_GAMEPAD_LEFT_THUMB, 0, 0},
    {"RS", X_INPUT_GAMEPAD_RIGHT_THUMB, 0, 0},
    {"START", X_INPUT_GAMEPAD_START, 0, 0},
    {"BACK", X_INPUT_GAMEPAD_BACK, 0, 0},
    {"UP", X_INPUT_GAMEPAD_DPAD_UP, 0, 0},
    {"DOWN", X_INPUT_GAMEPAD_DPAD_DOWN, 0, 0},
    {"LEFT", X_INPUT_GAMEPAD_DPAD_LEFT, 0, 0},
    {"RIGHT", X_INPUT_GAMEPAD_DPAD_RIGHT, 0, 0},
    {"FWD", 0, 0, 1},
    {"AWAY", 0, 0, -1},
};

// "LB+B" -> buttons and triggers. False on an unknown name.
bool ParseCombo(std::string_view text, uint16_t& buttons, uint8_t& triggers, int8_t& forward) {
  buttons = 0;
  triggers = 0;
  forward = 0;
  size_t start = 0;
  while (start <= text.size()) {
    size_t end = text.find('+', start);
    if (end == std::string_view::npos) end = text.size();
    std::string token(text.substr(start, end - start));
    std::transform(token.begin(), token.end(), token.begin(), [](unsigned char c) { return char(std::toupper(c)); });
    token.erase(std::remove_if(token.begin(), token.end(), [](unsigned char c) { return std::isspace(c); }),
                token.end());
    if (!token.empty()) {
      const Token* found = nullptr;
      for (const auto& t : kTokens) {
        if (t.name == token) found = &t;
      }
      if (!found) return false;
      buttons |= found->buttons;
      triggers |= found->triggers;
      if (found->forward) forward = found->forward;
    }
    start = end + 1;
  }
  return true;
}

std::string ComboText(uint16_t buttons, uint8_t triggers, int8_t forward) {
  std::string out;
  for (const auto& t : kTokens) {
    const bool on = (t.buttons && (buttons & t.buttons) == t.buttons) || (t.triggers && (triggers & t.triggers)) ||
                    (t.forward && t.forward == forward);
    if (on) out += (out.empty() ? "" : "+") + std::string(t.name);
  }
  return out;
}

const char* KindName(ControlKind k) {
  switch (k) {
    case ControlKind::kStick: return "stick";
    case ControlKind::kDpad: return "dpad";
    case ControlKind::kSequence: return "sequence";
    case ControlKind::kFlip: return "flip";
    case ControlKind::kFloatStick: return "floatstick";
    case ControlKind::kButton:
    default: return "button";
  }
}

bool Slides(ControlKind k) { return k == ControlKind::kButton; }

// android-port (vc10): touch_controls_movement.
bool MovementShows(ControlKind k) {
  const std::string& m = REXCVAR_GET(touch_controls_movement);
  if (k == ControlKind::kFloatStick) return m != "dpad";
  if (k == ControlKind::kDpad) return m == "dpad" || m == "both";
  return true;
}
bool IsStick(ControlKind k) { return k == ControlKind::kFloatStick || k == ControlKind::kDpad; }

geometry::StickParams StickParamsNow() {
  geometry::StickParams p;
  p.dead = float(REXCVAR_GET(touch_controls_stick_deadzone)) / 100.0f;
  p.release_dead = p.dead * 0.8f;
  p.diagonal_bias = float(REXCVAR_GET(touch_controls_diagonal_bias));
  return p;
}
}  // namespace

bool TouchControlsEnabled() { return REXCVAR_GET(touch_controls) != "off"; }

TouchControls& TouchControls::Get() {
  static TouchControls instance;
  return instance;
}

TouchControls::TouchControls() : controls_(DefaultLayout()) { playing_.reserve(16); }

std::vector<TouchControls::Control> TouchControls::DefaultLayout() {
  // Landscape phone, fighting-game layout. Sizes and offsets are written in pixels of a 1080-pixel-high screen
  // (Galaxy A16: 2340x1080) and stored as fractions of the height, so they scale with the panel and with
  // touch_controls_scale. Offsets are from the edges of the SAFE area (cut-out / gesture insets excluded).
  constexpr float k = 1.0f / 1080.0f;
  auto button = [&](const char* label, const char* sub, uint32_t accent, uint16_t buttons, uint8_t triggers,
                    HAnchor side, bool bottom, float x, float y, float r) {
    Control c;
    c.kind = ControlKind::kButton;
    c.label = label;
    c.sublabel = sub;
    c.accent = accent;
    c.buttons = buttons;
    c.triggers = triggers;
    c.side = side;
    c.bottom = bottom;
    c.nx = x * k;
    c.ny = y * k;
    c.nr = r * k;
    return c;
  };
  // ios-port (build 9): positions and sizes come from touch_layout.h (checked on the host by
  // tools/tests/touch_layout_test.cpp for the iPhone XR and 16e: no overlaps, >= 44 pt hit circles, inside the safe area).
  // touch_controls_movement = "both" shows the d-pad AND the stick: the d-pad sits in the bottom-left corner and the
  // stick's resting place to its right; the stick still floats (a thumb landing anywhere on the left 45 % that is not on
  // a button or the d-pad is the stick), and its base is drawn off the d-pad (layout::DrawnStickBase).
  const bool both = REXCVAR_GET(touch_controls_movement) == "both";
  layout::Spec specs[size_t(layout::Role::kCount)];
  layout::DefaultSpecs(both, specs);
  auto spec = [&](layout::Role role) -> const layout::Spec& { return specs[size_t(role)]; };
  auto side_of = [](layout::Side s) {
    return s == layout::Side::kRight ? HAnchor::kRight : s == layout::Side::kCenter ? HAnchor::kCenter : HAnchor::kLeft;
  };
  Control stick;
  stick.kind = ControlKind::kFloatStick;
  stick.side = side_of(spec(layout::Role::kStick).side);
  stick.bottom = spec(layout::Role::kStick).bottom;
  stick.nx = spec(layout::Role::kStick).x * k;
  stick.ny = spec(layout::Role::kStick).y * k;
  stick.nr = spec(layout::Role::kStick).r * k;
  stick.zone = layout::kStickZone;
  // android-port (vc10): the fixed 8-way d-pad (touch_controls_movement = dpad / both): bottom left, a finger on it
  // keeps it while sliding between directions (no lift between down and down-forward).
  Control dpad;
  dpad.kind = ControlKind::kDpad;
  dpad.side = side_of(spec(layout::Role::kDpad).side);
  dpad.bottom = spec(layout::Role::kDpad).bottom;
  dpad.nx = spec(layout::Role::kDpad).x * k;
  dpad.ny = spec(layout::Role::kDpad).y * k;
  dpad.nr = spec(layout::Role::kDpad).r * k;
  dpad.label = "D-pad";
  // A fighting button: its role (the MK9 action, drawn small) and the Xbox input its touch_map_* cvar names (drawn
  // big). A value that does not parse keeps MK9's default.
  auto fight = [&](const char* role, const std::string& mapped, const char* fallback, uint32_t accent, HAnchor side,
                   bool bottom, float x, float y, float r) {
    uint16_t buttons = 0;
    uint8_t triggers = 0;
    int8_t forward = 0;
    std::string label = mapped;
    if (!ParseCombo(mapped, buttons, triggers, forward) || (buttons == 0 && triggers == 0)) {
      label = fallback;
      ParseCombo(fallback, buttons, triggers, forward);
    }
    std::transform(label.begin(), label.end(), label.begin(), [](unsigned char ch) { return char(std::toupper(ch)); });
    Control c = button("", role, accent, buttons, triggers, side, bottom, x, y, r);
    c.label = label;
    return c;
  };
  auto fight_at = [&](const char* role, const std::string& mapped, const char* fallback, uint32_t accent,
                      layout::Role r) {
    const layout::Spec& p = spec(r);
    return fight(role, mapped, fallback, accent, side_of(p.side), p.bottom, p.x, p.y, p.r);
  };
  auto button_at = [&](const char* label, uint16_t buttons, layout::Role r) {
    const layout::Spec& p = spec(r);
    return button(label, "", 0, buttons, 0, side_of(p.side), p.bottom, p.x, p.y, p.r);
  };
  return {
      stick,
      dpad,
      // Face buttons: the Xbox diamond, 168 px wide, 135 px from the diamond centre (23 px gaps), bottom right.
      // MK9 (360 default): X Front Punch, Y Back Punch, A Front Kick, B Back Kick.
      fight_at("BP", REXCVAR_GET(touch_map_bp), "Y", 0xF2C230, layout::Role::kBP),
      fight_at("FP", REXCVAR_GET(touch_map_fp), "X", 0x3C8DE6, layout::Role::kFP),
      fight_at("BK", REXCVAR_GET(touch_map_bk), "B", 0xE5483F, layout::Role::kBK),
      fight_at("FK", REXCVAR_GET(touch_map_fk), "A", 0x5DC21E, layout::Role::kFK),
      // Block (RT): big, left of the diamond, low. Enhanced specials = the special's last button + Block, so Block
      // sits next to the diamond for a two-thumb (or slide) press.
      fight_at("BLOCK", REXCVAR_GET(touch_map_block), "RT", 0, layout::Role::kBlock),
      // vc10: MK9's 360 default is RB Throw, LB Tag, LT Flip Stance.
      fight_at("THROW", REXCVAR_GET(touch_map_throw), "RB", 0, layout::Role::kThrow),
      fight_at("FLIP", REXCVAR_GET(touch_map_flip), "LT", 0, layout::Role::kFlip),
      fight_at("TAG", REXCVAR_GET(touch_map_tag), "LB", 0, layout::Role::kTag),
      // Both triggers in one tap (MK9's X-ray input on the 360 pad: Flip Stance + Block, with a full meter).
      fight_at("X-RAY", REXCVAR_GET(touch_map_xray), "LT+RT", 0, layout::Role::kXray),
      // Menu buttons, small, top centre.
      button_at("Back", X_INPUT_GAMEPAD_BACK, layout::Role::kBack),
      button_at("Start", X_INPUT_GAMEPAD_START, layout::Role::kStart),
  };
}

// android-port (vc10): the built-in layout again, with the cvars as they are now (mk9.toml is read after the pad
// object is first made). A loaded touch_layout.toml replaces it afterwards.
void TouchControls::ResetToDefaultLayout() {
  std::vector<Control> fresh = DefaultLayout();
  std::lock_guard lock(mutex_);
  controls_ = std::move(fresh);
  ClearFingersLocked();
  playing_.clear();
  if (width_ > 0 && height_ > 0) RecomputeLocked();
}

void TouchControls::SetPressFeedback(std::function<void()> feedback) {
  std::lock_guard lock(mutex_);
  feedback_ = std::move(feedback);
}

void TouchControls::Layout(float width, float height, float inset_left, float inset_top, float inset_right,
                           float inset_bottom) {
  std::lock_guard lock(mutex_);
  const float scale = float(REXCVAR_GET(touch_controls_scale)) / 100.0f;
  if (width == width_ && height == height_ && scale == applied_scale_ && inset_left == inset_l_ &&
      inset_top == inset_t_ && inset_right == inset_r_ && inset_bottom == inset_b_) {
    return;
  }
  width_ = width;
  height_ = height;
  inset_l_ = std::max(0.0f, inset_left);
  inset_t_ = std::max(0.0f, inset_top);
  inset_r_ = std::max(0.0f, inset_right);
  inset_b_ = std::max(0.0f, inset_bottom);
  applied_scale_ = scale;
  RecomputeLocked();
}

bool TouchControls::HasLayout() {
  std::lock_guard lock(mutex_);
  return width_ > 0 && height_ > 0;
}

float TouchControls::LayoutWidth() {
  std::lock_guard lock(mutex_);
  return width_;
}

void TouchControls::RecomputeLocked() {
  const float h = height_;
  const float s = applied_scale_ > 0 ? applied_scale_ : 1.0f;
  const layout::SafeArea safe{inset_l_, inset_t_, width_ - inset_r_, height_ - inset_b_};
  for (auto& c : controls_) {
    // Offsets scale away from the edge the control is anchored to, so a bigger pad grows inwards (touch_layout.h).
    const layout::Side side = c.side == HAnchor::kRight    ? layout::Side::kRight
                              : c.side == HAnchor::kCenter ? layout::Side::kCenter
                                                           : layout::Side::kLeft;
    const layout::Placed p = layout::Place(side, c.bottom, c.nx, c.ny, c.nr, h, s, safe);
    c.x = p.x;
    c.y = p.y;
    c.r = p.r;
    c.zone_right = c.kind == ControlKind::kFloatStick ? std::max(safe.left + c.r, c.zone * width_) : 0;
  }
  ClearFingersLocked();
}

int TouchControls::ButtonAt(float x, float y) const {
  // The button whose (enlarged, fat-finger) circle holds the point, nearest relative to its size: neighbours'
  // enlarged circles overlap, so there is no dead gap when a thumb rolls from one button to the next.
  int best = -1;
  float best_d = 0;
  for (size_t i = 0; i < controls_.size(); ++i) {
    const auto& c = controls_[i];
    if (c.kind == ControlKind::kFloatStick || c.r <= 0 || !MovementShows(c.kind)) continue;
    const float dx = x - c.x, dy = y - c.y;
    const float d = std::sqrt(dx * dx + dy * dy) / c.r;
    // ios-port (build 7): with the stick shown too ("both"), the d-pad's catch area is smaller (1.3 radii) so the
    // stick keeps the space right of and above it.
    // ios-port (build 9): the reaches are touch_layout.h's (buttons 1.12: the diamond's hit circles do not overlap).
    const float reach = c.kind == ControlKind::kDpad
                            ? (REXCVAR_GET(touch_controls_movement) == "both" ? layout::kDpadReachBoth
                                                                              : layout::kDpadReachAlone)
                            : c.kind == ControlKind::kStick ? layout::kStickReach : layout::kButtonReach;
    if (d <= reach && (best < 0 || d < best_d)) {
      best = int(i);
      best_d = d;
    }
  }
  return best;
}

int TouchControls::HitTest(float x, float y) const {
  const int button = ButtonAt(x, y);
  if (button >= 0) return button;
  for (size_t i = 0; i < controls_.size(); ++i) {
    const auto& c = controls_[i];
    if (c.kind == ControlKind::kFloatStick && x <= c.zone_right && MovementShows(c.kind)) return int(i);
  }
  return -1;
}

bool TouchControls::VisibleLocked() const {
  const std::string& mode = REXCVAR_GET(touch_controls);
  if (mode == "on") return true;
  if (mode == "auto") return physical_pads_ == 0;
  return false;
}

bool TouchControls::Visible() {
  std::lock_guard lock(mutex_);
  return VisibleLocked();
}

void TouchControls::ClearFingersLocked() {
  for (auto& f : fingers_) f = Finger{};
}

void TouchControls::SetPhysicalPadCount(int count) {
  std::lock_guard lock(mutex_);
  if (count != physical_pads_) {
    physical_pads_ = count;
    if (!VisibleLocked()) {
      ClearFingersLocked();
      playing_.clear();
    }
  }
}

float TouchControls::Opacity() const { return float(REXCVAR_GET(touch_controls_opacity)) / 100.0f; }

bool TouchControls::PressedLocked(int control) {
  if (control < 0) return false;
  const Control& c = controls_[control];
  if (c.kind == ControlKind::kSequence) {
    if (playing_.size() < playing_.capacity()) playing_.push_back(Playing{&c, std::chrono::steady_clock::now(), facing_});
  } else if (c.kind == ControlKind::kFlip) {
    facing_ = -facing_;
  } else if (IsStick(c.kind) || c.kind == ControlKind::kStick) {
    return false;  // no tick for the stick landing, only for buttons
  }
  return REXCVAR_GET(touch_controls_haptics);
}

TouchControls::Finger* TouchControls::FindFinger(uint32_t id) {
  for (auto& f : fingers_) {
    if (f.used && f.id == id) return &f;
  }
  return nullptr;
}

void TouchControls::UpdateStickLocked(Finger& f) {
  if (f.control < 0) return;
  const Control& c = controls_[f.control];
  if (c.kind == ControlKind::kFloatStick) {
    // The base follows a finger dragged past its rim, so a reversal (forward -> back) is always one radius away.
    float dx = f.x - f.cx, dy = f.y - f.cy;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len > c.r && len > 0) {
      const float pull = (len - c.r) / len;
      f.cx += dx * pull;
      f.cy += dy * pull;
      dx = f.x - f.cx;
      dy = f.y - f.cy;
    }
    f.sector = geometry::StickSector(dx, dy, c.r, f.sector, StickParamsNow());
  } else if (c.kind == ControlKind::kDpad) {
    f.sector = geometry::StickSector(f.x - c.x, f.y - c.y, c.r, f.sector, StickParamsNow());
  }
}

bool TouchControls::OwnsPointer(uint32_t pointer_id) {
  std::lock_guard lock(mutex_);
  const Finger* f = FindFinger(pointer_id);
  return f && f->control >= 0;
}

bool TouchControls::HandleTouch(uint32_t pointer_id, int action, float x, float y) {
  bool tick = false;
  bool owned = false;
  std::function<void()>* feedback = nullptr;
  {
    std::lock_guard lock(mutex_);
    if (!VisibleLocked() || height_ <= 0) {
      ClearFingersLocked();
      return false;
    }
    switch (action) {
      case kActionDown: {
        Finger* f = FindFinger(pointer_id);
        if (!f) {
          for (auto& slot : fingers_) {
            if (!slot.used) {
              f = &slot;
              break;
            }
          }
        }
        if (!f) return false;  // more than kMaxFingers fingers: ignored
        const int hit = HitTest(x, y);
        *f = Finger{true, pointer_id, hit, x, y, x, y, -1};
        UpdateStickLocked(*f);
        tick = PressedLocked(hit);
        owned = hit >= 0;
        break;
      }
      case kActionMove: {
        Finger* f = FindFinger(pointer_id);
        if (!f) return false;
        f->x = x;
        f->y = y;
        // Slide: a finger on a button (or on nothing outside the stick zone) that moves onto another button
        // presses that one and lets go of the first. The stick keeps its finger until it lifts.
        if (f->control < 0 || Slides(controls_[f->control].kind)) {
          const int hit = ButtonAt(x, y);
          if (hit != f->control && (hit < 0 || Slides(controls_[hit].kind))) {
            f->control = hit;
            tick = PressedLocked(hit);
          }
        } else {
          UpdateStickLocked(*f);
        }
        owned = f->control >= 0;
        break;
      }
      case kActionUp:
      case kActionCancel:
      default: {
        Finger* f = FindFinger(pointer_id);
        if (!f) return false;
        owned = f->control >= 0;
        *f = Finger{};  // a lifted stick finger re-centres (neutral) at once
        break;
      }
    }
    if (tick && feedback_) feedback = &feedback_;
  }
  // The haptic call (JNI on Android) runs outside the lock so a poll from the game never waits on it.
  if (feedback) (*feedback)();
  return owned;
}

void TouchControls::ReleaseAll() {
  std::lock_guard lock(mutex_);
  ClearFingersLocked();
  playing_.clear();
}

X_INPUT_GAMEPAD TouchControls::Snapshot() {
  std::lock_guard lock(mutex_);
  X_INPUT_GAMEPAD pad;
  std::memset(&pad, 0, sizeof(pad));
  if (!VisibleLocked()) return pad;
  uint16_t buttons = 0;
  uint8_t triggers = 0;
  float lx = 0, ly = 0;
  for (const Finger& f : fingers_) {
    if (!f.used || f.control < 0) continue;
    const Control& c = controls_[f.control];
    switch (c.kind) {
      case ControlKind::kButton:
        buttons |= c.buttons;
        triggers |= c.triggers;
        break;
      case ControlKind::kFloatStick:
        // 8-way: the same direction as the d-pad AND as the left stick at full tilt (diagonals on both axes),
        // so the game sees one consistent direction whichever it reads.
        if (f.sector >= 0) {
          buttons |= geometry::kSectorDpad[f.sector];
          lx = float(geometry::kSectorX[f.sector]);
          ly = float(geometry::kSectorY[f.sector]);
        }
        break;
      case ControlKind::kDpad:
        // vc10: as the floating stick, the d-pad AND the left stick, so menus and fights read one direction.
        if (f.sector >= 0) {
          buttons |= geometry::kSectorDpad[f.sector];
          lx = float(geometry::kSectorX[f.sector]);
          ly = float(geometry::kSectorY[f.sector]);
        }
        break;
      case ControlKind::kStick: {
        float dx = (f.x - c.x) / c.r, dy = (f.y - c.y) / c.r;
        const float len = std::sqrt(dx * dx + dy * dy);
        const float dead = float(REXCVAR_GET(touch_controls_stick_deadzone)) / 100.0f;
        if (len < dead || len <= 0) {
          dx = dy = 0;
        } else {
          const float m = std::min(1.0f, (len - dead) / (1.0f - dead)) / len;
          dx *= m;
          dy *= m;
        }
        lx = dx;
        ly = -dy;  // screen y grows downwards; XInput's up is positive
        break;
      }
      case ControlKind::kSequence:
      case ControlKind::kFlip:
        break;
    }
  }
  // Sequences: the step the clock is in; finished ones are dropped.
  const auto now = std::chrono::steady_clock::now();
  std::erase_if(playing_, [&](const Playing& p) {
    int64_t t = std::chrono::duration_cast<std::chrono::milliseconds>(now - p.start).count();
    for (const SequenceStep& s : p.control->sequence) {
      if (t < s.ms) {
        buttons |= s.buttons;
        triggers |= s.triggers;
        if (s.forward) {
          buttons |= (s.forward * p.facing > 0) ? X_INPUT_GAMEPAD_DPAD_RIGHT : X_INPUT_GAMEPAD_DPAD_LEFT;
        }
        return false;
      }
      t -= s.ms;
    }
    return true;
  });
  pad.buttons = buttons;
  pad.left_trigger = (triggers & kLT) ? 255 : 0;
  pad.right_trigger = (triggers & kRT) ? 255 : 0;
  pad.thumb_lx = int16_t(std::clamp(lx, -1.0f, 1.0f) * 32767.0f);
  pad.thumb_ly = int16_t(std::clamp(ly, -1.0f, 1.0f) * 32767.0f);
  return pad;
}

void TouchControls::DrawItems(DrawList& out) {
  std::lock_guard lock(mutex_);
  out.count = 0;
  if (!VisibleLocked() || height_ <= 0) return;
  const float safe_l = inset_l_, safe_r = width_ - inset_r_, safe_t = inset_t_, safe_b = height_ - inset_b_;
  // ios-port (build 9): the d-pad the floating stick's base keeps clear of.
  bool dpad_shown = false;
  layout::Placed dpad_placed{0, 0, 0};
  for (const Control& c : controls_) {
    if (c.kind == ControlKind::kDpad && MovementShows(c.kind) && c.r > 0) {
      dpad_shown = true;
      dpad_placed = layout::Placed{c.x, c.y, c.r};
      break;
    }
  }
  for (size_t i = 0; i < controls_.size() && out.count < out.items.size(); ++i) {
    const Control& c = controls_[i];
    if (!MovementShows(c.kind)) continue;  // vc10: touch_controls_movement
    DrawItem d{c.kind, c.label.c_str(), c.sublabel.c_str(), c.accent, c.x, c.y, c.r, c.x, c.y, false, false, 0};
    if (c.kind == ControlKind::kFlip) d.label = facing_ > 0 ? "P1>" : "<P1";
    bool any = false;
    for (const Finger& f : fingers_) {
      if (!f.used || f.control != int(i)) continue;
      if (c.kind == ControlKind::kFloatStick) {
        if (any) continue;  // one base drawn (a second finger in the zone is the same stick)
        any = true;
        // The base is drawn inside the safe area and (build 9) off the d-pad; the knob keeps its offset from the
        // real centre.
        float bx = 0, by = 0;
        layout::DrawnStickBase(f.cx, f.cy, c.r, layout::SafeArea{safe_l, safe_t, safe_r, safe_b}, dpad_shown,
                               dpad_placed, layout::kStickDpadGapUnits / 1080.0f * height_, bx, by);
        float kx = f.x - f.cx, ky = f.y - f.cy;
        const float len = std::sqrt(kx * kx + ky * ky);
        if (len > c.r && len > 0) {
          kx *= c.r / len;
          ky *= c.r / len;
        }
        d.x = bx;
        d.y = by;
        d.knob_x = bx + kx;
        d.knob_y = by + ky;
        d.pressed = true;
        if (f.sector >= 0) d.dpad_bits = geometry::kSectorDpad[f.sector];
      } else {
        d.pressed = true;
        if (c.kind == ControlKind::kStick) {
          float dx = f.x - c.x, dy = f.y - c.y;
          const float len = std::sqrt(dx * dx + dy * dy);
          if (len > c.r) {
            dx *= c.r / len;
            dy *= c.r / len;
          }
          d.knob_x = c.x + dx;
          d.knob_y = c.y + dy;
        } else if (c.kind == ControlKind::kDpad && f.sector >= 0) {
          d.dpad_bits |= geometry::kSectorDpad[f.sector];
        }
      }
    }
    if (c.kind == ControlKind::kFloatStick && !any) d.idle = true;
    for (const auto& p : playing_) {
      if (p.control == &c) d.pressed = true;
    }
    out.items[out.count++] = d;
  }
}

bool TouchControls::LoadLayout(const std::filesystem::path& path, std::string* error) {
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) return false;
  auto fail = [&](std::string message) {
    if (error) *error = path.string() + ": " + message;
    return false;
  };
  toml::table root;
#if TOML_EXCEPTIONS
  try {
    root = toml::parse_file(path.string());
  } catch (const toml::parse_error& e) {
    return fail(std::string(e.description()));
  }
#else
  auto result = toml::parse_file(path.string());
  if (!result) return fail(std::string(result.error().description()));
  root = std::move(result).table();
#endif
  const toml::array* list = root["control"].as_array();
  if (!list || list->empty()) return fail("no [[control]] entries");
  std::vector<Control> loaded;
  for (const auto& node : *list) {
    const toml::table* t = node.as_table();
    if (!t) return fail("[[control]] is not a table");
    Control c;
    const std::string kind = (*t)["kind"].value_or(std::string("button"));
    c.kind = kind == "stick" ? ControlKind::kStick
             : kind == "floatstick" ? ControlKind::kFloatStick
             : kind == "dpad" ? ControlKind::kDpad
             : kind == "sequence" ? ControlKind::kSequence
             : kind == "flip" ? ControlKind::kFlip
                              : ControlKind::kButton;
    c.label = (*t)["label"].value_or(std::string());
    c.sublabel = (*t)["sublabel"].value_or(std::string());
    c.accent = uint32_t((*t)["accent"].value_or(int64_t(0))) & 0xFFFFFFu;
    const std::string side = (*t)["side"].value_or(std::string("left"));
    c.side = side == "right" ? HAnchor::kRight : side == "center" ? HAnchor::kCenter : HAnchor::kLeft;
    c.nx = float((*t)["x"].value_or(0.2));
    const float y = float((*t)["y"].value_or(0.5));
    c.nr = float((*t)["r"].value_or(0.07));
    c.zone = float((*t)["zone"].value_or(0.45));
    // anchor = "top" | "bottom": y is the distance from that edge of the safe area. Without it (older files),
    // y is the position from the top, and a control below the middle keeps its distance from the bottom.
    const std::string anchor = (*t)["anchor"].value_or(std::string());
    if (anchor == "top" || anchor == "bottom") {
      c.bottom = anchor == "bottom";
      c.ny = y;
    } else {
      c.bottom = y > 0.5f;
      c.ny = c.bottom ? 1.0f - y : y;
    }
    if (c.kind == ControlKind::kButton) {
      int8_t fwd = 0;
      const std::string press = (*t)["press"].value_or(c.label);
      if (!ParseCombo(press, c.buttons, c.triggers, fwd)) return fail("unknown button in \"" + press + "\"");
      if (c.label.empty()) c.label = press;
    } else if (c.kind == ControlKind::kSequence) {
      // steps = ["DOWN 40", "DOWN+FWD 40", "FWD+X 60"]: what is held, then for how many milliseconds.
      const toml::array* steps = (*t)["steps"].as_array();
      if (!steps) return fail("sequence \"" + c.label + "\" has no steps");
      for (const auto& sn : *steps) {
        const std::string text = sn.value_or(std::string());
        std::istringstream in(text);
        std::string combo;
        int ms = 50;
        in >> combo >> ms;
        SequenceStep step;
        if (!ParseCombo(combo, step.buttons, step.triggers, step.forward))
          return fail("unknown input in step \"" + text + "\"");
        step.ms = uint16_t(std::clamp(ms, 1, 2000));
        c.sequence.push_back(step);
      }
    }
    loaded.push_back(std::move(c));
  }
  if (loaded.size() > kMaxControls) return fail("more than 32 controls");
  std::lock_guard lock(mutex_);
  controls_ = std::move(loaded);
  ClearFingersLocked();
  playing_.clear();
  RecomputeLocked();
  return true;
}

bool TouchControls::SaveLayout(const std::filesystem::path& path) const {
  std::ostringstream out;
  {
    std::lock_guard lock(mutex_);
    out << "# On-screen pad layout (rex/input/touch/touch_controls.h). x, y, r: fractions of the screen height,\n"
           "# measured inside the safe area: x from the left / right edge (side = \"left\" / \"right\") or signed from\n"
           "# the centre (side = \"center\"), y from the top / bottom edge (anchor). floatstick: x, y = resting place,\n"
           "# r = base radius, zone = fraction of the screen width where a finger spawns the stick.\n";
    for (const Control& c : controls_) {
      out << "\n[[control]]\nkind = \"" << KindName(c.kind) << "\"\n";
      out << "label = " << toml::value<std::string>(c.label) << "\n";
      if (!c.sublabel.empty()) out << "sublabel = " << toml::value<std::string>(c.sublabel) << "\n";
      if (c.accent) out << "accent = " << c.accent << "\n";
      out << "side = \""
          << (c.side == HAnchor::kRight ? "right" : c.side == HAnchor::kCenter ? "center" : "left") << "\"\n";
      out << "anchor = \"" << (c.bottom ? "bottom" : "top") << "\"\n";
      out << "x = " << c.nx << "\ny = " << c.ny << "\nr = " << c.nr << "\n";
      if (c.kind == ControlKind::kFloatStick) out << "zone = " << c.zone << "\n";
      if (c.kind == ControlKind::kButton) {
        out << "press = \"" << ComboText(c.buttons, c.triggers, 0) << "\"\n";
      } else if (c.kind == ControlKind::kSequence) {
        out << "steps = [";
        for (size_t i = 0; i < c.sequence.size(); ++i) {
          const auto& s = c.sequence[i];
          out << (i ? ", " : "") << "\"" << ComboText(s.buttons, s.triggers, s.forward) << " " << s.ms << "\"";
        }
        out << "]\n";
      }
    }
  }
  std::error_code ec;
  const auto temp = std::filesystem::path(path).concat(".tmp");
  {
    std::ofstream f(temp, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f << out.str();
    if (!f) return false;
  }
  std::filesystem::rename(temp, path, ec);
  return !ec;
}

}  // namespace rex::input::touch
