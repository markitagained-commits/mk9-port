/**
 * @file        input/touch/touch_controls.cpp
 * @brief       On-screen Xbox 360 pad: layout, hit testing, multitouch, macros, sequences, XInput state
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/input/touch/touch_controls.h>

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
REXCVAR_DEFINE_BOOL(touch_controls_haptics, true, "Input", "A short vibration on every on-screen press");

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
    case ControlKind::kButton:
    default: return "button";
  }
}

uint16_t DpadBits(float dx, float dy, float r) {
  // 8-way: a direction counts once the finger is a third of the radius out along it, so diagonals hold two.
  const float t = r * 0.33f;
  uint16_t bits = 0;
  if (dy < -t) bits |= X_INPUT_GAMEPAD_DPAD_UP;
  if (dy > t) bits |= X_INPUT_GAMEPAD_DPAD_DOWN;
  if (dx < -t) bits |= X_INPUT_GAMEPAD_DPAD_LEFT;
  if (dx > t) bits |= X_INPUT_GAMEPAD_DPAD_RIGHT;
  return bits;
}

bool Slides(ControlKind k) { return k == ControlKind::kButton; }
}  // namespace

bool TouchControlsEnabled() { return REXCVAR_GET(touch_controls) != "off"; }

TouchControls& TouchControls::Get() {
  static TouchControls instance;
  return instance;
}

TouchControls::TouchControls() : controls_(DefaultLayout()) {}

std::vector<TouchControls::Control> TouchControls::DefaultLayout() {
  // Landscape phone (16:9 to 21:9): movement under the left thumb, the face buttons in the Xbox diamond under the
  // right thumb, shoulders and triggers above them, Back/Start at the top centre, a two-trigger macro and the facing
  // flip. Fractions of the window height; left controls measured from the left edge, right ones from the right edge.
  auto make = [](ControlKind kind, std::string label, uint16_t buttons, uint8_t triggers, bool right, float x, float y,
                 float r) {
    Control c;
    c.kind = kind;
    c.label = std::move(label);
    c.buttons = buttons;
    c.triggers = triggers;
    c.right_side = right;
    c.nx = x;
    c.ny = y;
    c.nr = r;
    return c;
  };
  return {
      make(ControlKind::kStick, "", 0, 0, false, 0.26f, 0.68f, 0.17f),
      make(ControlKind::kDpad, "", 0, 0, false, 0.62f, 0.80f, 0.10f),
      make(ControlKind::kButton, "A", X_INPUT_GAMEPAD_A, 0, true, 0.30f, 0.82f, 0.075f),
      make(ControlKind::kButton, "B", X_INPUT_GAMEPAD_B, 0, true, 0.15f, 0.67f, 0.075f),
      make(ControlKind::kButton, "X", X_INPUT_GAMEPAD_X, 0, true, 0.45f, 0.67f, 0.075f),
      make(ControlKind::kButton, "Y", X_INPUT_GAMEPAD_Y, 0, true, 0.30f, 0.52f, 0.075f),
      make(ControlKind::kButton, "LB", X_INPUT_GAMEPAD_LEFT_SHOULDER, 0, false, 0.16f, 0.30f, 0.065f),
      make(ControlKind::kButton, "LT", 0, kLT, false, 0.16f, 0.13f, 0.065f),
      make(ControlKind::kButton, "RB", X_INPUT_GAMEPAD_RIGHT_SHOULDER, 0, true, 0.16f, 0.30f, 0.065f),
      make(ControlKind::kButton, "RT", 0, kRT, true, 0.16f, 0.13f, 0.065f),
      // Both triggers in one tap (MK9's X-ray input on the 360 pad, with a full meter).
      make(ControlKind::kButton, "LT+RT", 0, kLT | kRT, true, 0.36f, 0.20f, 0.06f),
      make(ControlKind::kFlip, "<>", 0, 0, false, 0.40f, 0.22f, 0.05f),
      make(ControlKind::kButton, "Back", X_INPUT_GAMEPAD_BACK, 0, false, 0.62f, 0.10f, 0.05f),
      make(ControlKind::kButton, "Start", X_INPUT_GAMEPAD_START, 0, true, 0.62f, 0.10f, 0.05f),
  };
}

void TouchControls::SetPressFeedback(std::function<void()> feedback) {
  std::lock_guard lock(mutex_);
  feedback_ = std::move(feedback);
}

void TouchControls::Layout(float width, float height) {
  std::lock_guard lock(mutex_);
  const float scale = float(REXCVAR_GET(touch_controls_scale)) / 100.0f;
  if (width == width_ && height == height_ && scale == applied_scale_) return;
  width_ = width;
  height_ = height;
  applied_scale_ = scale;
  RecomputeLocked();
}

void TouchControls::RecomputeLocked() {
  const float h = height_;
  const float s = applied_scale_ > 0 ? applied_scale_ : 1.0f;
  for (auto& c : controls_) {
    // Positions scale around the corner the control belongs to, so a bigger pad grows inwards.
    const float cx = c.nx * h * s;
    c.x = c.right_side ? width_ - cx : cx;
    c.y = c.ny > 0.5f ? h - (1.0f - c.ny) * h * s : c.ny * h * s;
    c.r = c.nr * h * s;
  }
}

int TouchControls::HitTest(float x, float y) const {
  // The control whose (enlarged, fat-finger) circle holds the point, nearest relative to its size.
  int best = -1;
  float best_d = 0;
  for (size_t i = 0; i < controls_.size(); ++i) {
    const auto& c = controls_[i];
    const float dx = x - c.x, dy = y - c.y;
    const float d = std::sqrt(dx * dx + dy * dy) / c.r;
    const float reach = c.kind == ControlKind::kStick ? 1.6f : 1.25f;
    if (d <= reach && (best < 0 || d < best_d)) {
      best = int(i);
      best_d = d;
    }
  }
  return best;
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

void TouchControls::SetPhysicalPadCount(int count) {
  std::lock_guard lock(mutex_);
  if (count != physical_pads_) {
    physical_pads_ = count;
    if (!VisibleLocked()) {
      fingers_.clear();
      playing_.clear();
    }
  }
}

float TouchControls::Opacity() const { return float(REXCVAR_GET(touch_controls_opacity)) / 100.0f; }

void TouchControls::PressedLocked(int control) {
  if (control < 0) return;
  const Control& c = controls_[control];
  if (c.kind == ControlKind::kSequence) {
    playing_.push_back(Playing{&c, std::chrono::steady_clock::now(), facing_});
  } else if (c.kind == ControlKind::kFlip) {
    facing_ = -facing_;
  }
  if (feedback_ && REXCVAR_GET(touch_controls_haptics)) feedback_();
}

bool TouchControls::HandleTouch(uint32_t pointer_id, int action, float x, float y) {
  std::lock_guard lock(mutex_);
  if (!VisibleLocked() || height_ <= 0) {
    fingers_.clear();
    return false;
  }
  switch (action) {
    case kActionDown: {
      const int hit = HitTest(x, y);
      fingers_[pointer_id] = Finger{hit, x, y};
      PressedLocked(hit);
      return hit >= 0;
    }
    case kActionMove: {
      auto it = fingers_.find(pointer_id);
      if (it == fingers_.end()) return false;
      Finger& f = it->second;
      f.x = x;
      f.y = y;
      // Slide: a finger on a button (or macro, or nothing) that moves onto another button presses that one and lets
      // go of the first. The stick, the d-pad, sequences and flip keep their finger until it lifts.
      if (f.control < 0 || Slides(controls_[f.control].kind)) {
        const int hit = HitTest(x, y);
        if (hit != f.control && (hit < 0 || Slides(controls_[hit].kind))) {
          f.control = hit;
          PressedLocked(hit);
        }
      }
      return f.control >= 0;
    }
    case kActionUp:
    case kActionCancel:
    default: {
      auto it = fingers_.find(pointer_id);
      const bool had = it != fingers_.end() && it->second.control >= 0;
      if (it != fingers_.end()) fingers_.erase(it);
      return had;
    }
  }
}

void TouchControls::ReleaseAll() {
  std::lock_guard lock(mutex_);
  fingers_.clear();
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
  for (const auto& [id, f] : fingers_) {
    (void)id;
    if (f.control < 0) continue;
    const Control& c = controls_[f.control];
    switch (c.kind) {
      case ControlKind::kButton:
        buttons |= c.buttons;
        triggers |= c.triggers;
        break;
      case ControlKind::kDpad:
        buttons |= DpadBits(f.x - c.x, f.y - c.y, c.r);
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

std::vector<DrawItem> TouchControls::DrawItems() {
  std::lock_guard lock(mutex_);
  std::vector<DrawItem> items;
  if (!VisibleLocked() || height_ <= 0) return items;
  items.reserve(controls_.size());
  for (size_t i = 0; i < controls_.size(); ++i) {
    const Control& c = controls_[i];
    DrawItem d{c.kind, c.label, c.x, c.y, c.r, c.x, c.y, false, 0};
    if (c.kind == ControlKind::kFlip) d.label = facing_ > 0 ? "P1>" : "<P1";
    for (const auto& [id, f] : fingers_) {
      (void)id;
      if (f.control != int(i)) continue;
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
      } else if (c.kind == ControlKind::kDpad) {
        d.dpad_bits |= DpadBits(f.x - c.x, f.y - c.y, c.r);
      }
    }
    for (const auto& p : playing_) {
      if (p.control == &c) d.pressed = true;
    }
    items.push_back(d);
  }
  return items;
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
             : kind == "dpad" ? ControlKind::kDpad
             : kind == "sequence" ? ControlKind::kSequence
             : kind == "flip" ? ControlKind::kFlip
                              : ControlKind::kButton;
    c.label = (*t)["label"].value_or(std::string());
    c.right_side = (*t)["side"].value_or(std::string("left")) == "right";
    c.nx = float((*t)["x"].value_or(0.2));
    c.ny = float((*t)["y"].value_or(0.5));
    c.nr = float((*t)["r"].value_or(0.07));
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
  std::lock_guard lock(mutex_);
  controls_ = std::move(loaded);
  fingers_.clear();
  playing_.clear();
  RecomputeLocked();
  return true;
}

bool TouchControls::SaveLayout(const std::filesystem::path& path) const {
  std::ostringstream out;
  {
    std::lock_guard lock(mutex_);
    out << "# On-screen pad layout (rex/input/touch/touch_controls.h). x, y, r: fractions of the screen height; x from\n"
           "# the left edge (side = \"left\") or the right edge (side = \"right\"), y from the top.\n";
    for (const Control& c : controls_) {
      out << "\n[[control]]\nkind = \"" << KindName(c.kind) << "\"\n";
      out << "label = " << toml::value<std::string>(c.label) << "\n";
      out << "side = \"" << (c.right_side ? "right" : "left") << "\"\n";
      out << "x = " << c.nx << "\ny = " << c.ny << "\nr = " << c.nr << "\n";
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
