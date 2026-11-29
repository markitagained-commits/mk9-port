/**
 * @file        input/touch/touch_geometry.h
 * @brief       On-screen pad math with no dependencies (8-way stick sectors), unit-testable on any host
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <cmath>
#include <cstdint>

namespace rex::input::touch::geometry {

// X_INPUT_GAMEPAD_DPAD_* bits (rex/input/input.h); repeated here so the header stands alone.
constexpr uint16_t kDpadUp = 0x0001, kDpadDown = 0x0002, kDpadLeft = 0x0004, kDpadRight = 0x0008;

/// Sectors counter-clockwise from screen-right: 0 right, 1 up-right, 2 up, 3 up-left, 4 left, 5 down-left, 6 down,
/// 7 down-right. -1 = neutral.
constexpr uint16_t kSectorDpad[8] = {
    kDpadRight,           kDpadUp | kDpadRight, kDpadUp,   kDpadUp | kDpadLeft,
    kDpadLeft,            kDpadDown | kDpadLeft, kDpadDown, kDpadDown | kDpadRight,
};
constexpr int8_t kSectorX[8] = {1, 1, 0, -1, -1, -1, 0, 1};
constexpr int8_t kSectorY[8] = {0, 1, 1, 1, 0, -1, -1, -1};  // XInput: up is positive

struct StickParams {
  float dead = 0.15f;          // fraction of the radius: inside it the stick is neutral
  float release_dead = 0.12f;  // a held direction stays until the finger comes back inside this (hysteresis)
  float diagonal_bias = 6.0f;  // degrees: diagonal sectors are 45 + bias wide, the straight ones 45 - bias
  float hysteresis = 4.0f;     // degrees: a held sector keeps the finger this far past its edge
};

/// Half the width, in degrees, of sector s.
inline float SectorHalfWidth(int s, const StickParams& p) {
  return ((s & 1) ? 45.0f + p.diagonal_bias : 45.0f - p.diagonal_bias) * 0.5f;
}

/// Angular distance |a - b| in degrees, wrapped to [0, 180].
inline float AngleDistance(float a, float b) {
  float d = std::fmod(std::fabs(a - b), 360.0f);
  return d > 180.0f ? 360.0f - d : d;
}

/// The sector of a finger at (dx, dy) screen pixels from the stick centre (y down), radius r. `previous` is the
/// sector held until now (-1 none), for hysteresis on both the dead zone and the sector edges.
inline int StickSector(float dx, float dy, float r, int previous, const StickParams& p) {
  if (r <= 0) return -1;
  const float len = std::sqrt(dx * dx + dy * dy) / r;
  if (len < (previous >= 0 ? p.release_dead : p.dead)) return -1;
  float angle = std::atan2(-dy, dx) * (180.0f / 3.14159265358979f);
  if (angle < 0) angle += 360.0f;
  if (previous >= 0 && previous < 8 &&
      AngleDistance(angle, float(previous) * 45.0f) <= SectorHalfWidth(previous, p) + p.hysteresis) {
    return previous;
  }
  for (int s = 0; s < 8; ++s) {
    if (AngleDistance(angle, float(s) * 45.0f) <= SectorHalfWidth(s, p)) return s;
  }
  // Rounding on an edge: the nearest centre.
  return int(std::lround(angle / 45.0f)) & 7;
}

}  // namespace rex::input::touch::geometry
