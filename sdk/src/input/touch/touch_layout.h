/**
 * @file        input/touch/touch_layout.h
 * @brief       The built-in on-screen pad layout as numbers, and its placement math (no dependencies)
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * ios-port (build 9): pulled out of touch_controls.cpp so the very numbers and formulas the pad uses can be checked
 * on any host (tools/tests/touch_layout_test.cpp: every control's drawn circle and hit circle on the iPhone XR and the
 * iPhone 16e, asserted pairwise disjoint and at least 44 pt across, and inside the safe area).
 *
 * Units: positions and radii are in pixels of a 1080-pixel-high screen, stored as fractions of the window height
 * (k = 1/1080), measured from the edges of the SAFE area (notch / cut-out, home indicator), so the pad keeps its
 * proportions on every phone and grows with touch_controls_scale.
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace rex::input::touch::layout {

enum class Role : uint8_t {
  kStick,  // floating stick (x, y = resting place)
  kDpad,
  kBP, kFP, kBK, kFK,
  kBlock, kThrow, kFlip, kTag, kXray,
  kBack, kStart,
  kCount
};
enum class Side : uint8_t { kLeft, kRight, kCenter };

struct Spec {
  Role role;
  Side side;
  bool bottom;      // y measured up from the safe bottom edge (else down from the safe top edge)
  float x, y, r;    // 1080-units
};

// Hit radius of a control as a multiple of its drawn radius. Build 9: buttons 1.12 (was 1.2): the face diamond's
// fat-finger circles no longer overlap (a point maps to exactly one button even before the nearest-relative choice).
constexpr float kButtonReach = 1.12f;
constexpr float kDpadReachBoth = 1.3f;  // d-pad with the floating stick shown too: the stick keeps the space around it
constexpr float kDpadReachAlone = 1.6f;
constexpr float kStickReach = 1.6f;     // a fixed (non-floating) stick from a layout file

// The floating stick owns the left `kStickZone` of the window width (fingers not on a button there spawn it).
constexpr float kStickZone = 0.45f;
// Gap between a drawn floating-stick base and the d-pad, in 1080-units (22 = ~8 pt on a 390 pt-high phone; build 9).
constexpr float kStickDpadGapUnits = 22.0f;

// The built-in layout. `both`: touch_controls_movement = "both" (d-pad AND floating stick shown).
// Build 9: X-RAY r 50 -> 56, Back / Start r 46 -> 56 (y 62 -> 66), so every hit circle is >= 44 pt across on a 375 pt-high phone.
inline size_t DefaultSpecs(bool both, Spec* out /* [Role::kCount] */) {
  using R = Role;
  using S = Side;
  const Spec specs[] = {
      // Floating stick resting place (drawn faint while no finger is on it); r = full deflection.
      both ? Spec{R::kStick, S::kLeft, true, 640, 330, 130} : Spec{R::kStick, S::kLeft, true, 300, 300, 140},
      // Fixed 8-way d-pad, bottom-left corner.
      both ? Spec{R::kDpad, S::kLeft, true, 235, 235, 155} : Spec{R::kDpad, S::kLeft, true, 270, 270, 175},
      // Face buttons: the Xbox diamond, bottom right (MK9 360: Y BP, X FP, B BK, A FK).
      {R::kBP, S::kRight, true, 259, 394, 84},
      {R::kFP, S::kRight, true, 394, 259, 84},
      {R::kBK, S::kRight, true, 124, 259, 84},
      {R::kFK, S::kRight, true, 259, 124, 84},
      {R::kBlock, S::kRight, true, 610, 150, 100},
      {R::kThrow, S::kRight, true, 440, 520, 62},
      {R::kFlip, S::kRight, true, 640, 380, 62},
      {R::kTag, S::kRight, true, 100, 540, 62},
      {R::kXray, S::kRight, true, 270, 650, 56},
      {R::kBack, S::kCenter, false, -95, 66, 56},
      {R::kStart, S::kCenter, false, 95, 66, 56},
  };
  const size_t n = sizeof(specs) / sizeof(specs[0]);
  for (size_t i = 0; i < n; ++i) out[i] = specs[i];
  return n;
}

struct SafeArea {
  float left, top, right, bottom;  // edges in window pixels (right/bottom = width - inset, height - inset)
};

struct Placed {
  float x, y, r;
};

// Exactly TouchControls::RecomputeLocked's formula: fractions of the height, scaled away from the anchored edge.
inline Placed Place(Side side, bool bottom, float nx, float ny, float nr, float height, float scale,
                    const SafeArea& safe) {
  const float ox = nx * height * scale, oy = ny * height * scale;
  Placed p{};
  switch (side) {
    case Side::kLeft: p.x = safe.left + ox; break;
    case Side::kRight: p.x = safe.right - ox; break;
    case Side::kCenter: p.x = (safe.left + safe.right) * 0.5f + ox; break;
  }
  p.y = bottom ? safe.bottom - oy : safe.top + oy;
  p.r = nr * height * scale;
  return p;
}

// Where a floating-stick base is DRAWN for a logical base at (cx, cy): inside the safe area, and (build 9) never on
// the d-pad: pushed out along the line from the d-pad's centre until the two circles are `gap` pixels apart. The
// logic keeps the real base (the finger's own reference point); only the picture moves, and the knob keeps its offset
// from the real base, so what the thumb feels and what the eye sees stay in step.
inline void DrawnStickBase(float cx, float cy, float r, const SafeArea& safe, bool dpad_shown, const Placed& dpad,
                           float gap, float& bx, float& by) {
  bx = std::clamp(cx, safe.left + r, std::max(safe.left + r, safe.right - r));
  by = std::clamp(cy, safe.top + r, std::max(safe.top + r, safe.bottom - r));
  if (!dpad_shown || dpad.r <= 0) return;
  const float need = dpad.r + r + gap;
  for (int pass = 0; pass < 3; ++pass) {
    float dx = bx - dpad.x, dy = by - dpad.y;
    float len = std::sqrt(dx * dx + dy * dy);
    if (len >= need - 0.01f) return;
    if (len < 1e-3f) {
      dx = 1.0f;
      dy = 0.0f;
      len = 1.0f;
    }
    bx = dpad.x + dx / len * need;
    by = dpad.y + dy / len * need;
    // The safe area again; at a corner the push may need a second pass (the d-pad sits bottom-left, so up-right).
    const float cx2 = std::clamp(bx, safe.left + r, std::max(safe.left + r, safe.right - r));
    const float cy2 = std::clamp(by, safe.top + r, std::max(safe.top + r, safe.bottom - r));
    if (cx2 == bx && cy2 == by) return;
    bx = cx2;
    by = cy2;
  }
  // Still touching after the passes (a tiny screen): straight up from the d-pad, the one direction always free.
  float dx = bx - dpad.x, dy = by - dpad.y;
  if (std::sqrt(dx * dx + dy * dy) < need) {
    bx = std::max(bx, dpad.x);
    by = dpad.y - need;
  }
}

}  // namespace rex::input::touch::layout
