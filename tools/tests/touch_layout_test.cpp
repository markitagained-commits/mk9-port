// ios-port (build 9): host check of the built-in on-screen pad layout (sdk/src/input/touch/touch_layout.h), the
// numbers and formulas TouchControls itself uses, on the iPhone XR and the iPhone 16e in landscape.
//
//   clang++ -std=c++20 -O1 -I sdk/src tools/tests/touch_layout_test.cpp -o /tmp/touch_layout_test
//   /tmp/touch_layout_test [out.json]        (exit status 0 = every check passed)
//   python3 tools/tests/touch_layout_render.py out.json outdir/   (a mock PNG per device)
//
// Checks, for touch_controls_movement = "both" (the iOS default), "dpad" and "joystick":
//   1. every drawn circle lies inside the safe area (notch / cut-out side insets, home indicator);
//   2. drawn circles are pairwise apart by >= 4 pt (the floating stick's resting place included);
//   3. hit circles (drawn radius x reach) of the d-pad and every button are pairwise disjoint, and none touches the
//      floating stick's resting circle;
//   4. every hit circle is >= 44 pt across (Apple's minimum touch target);
//   5. the floating stick's zone (left 45 %) holds no right-hand button's hit circle;
//   6. for every spawn point on a 4 px grid of the stick zone that no button claims, the DRAWN stick base
//      (DrawnStickBase) is inside the safe area and >= the gap away from the d-pad.
#include "input/touch/touch_layout.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace rex::input::touch::layout;

namespace {

struct Device {
  const char* name;
  float width, height;   // window pixels, landscape
  float scale;           // pixels per point
  float inset_l, inset_t, inset_r, inset_b;  // points (UIKit safeAreaInsets in landscape)
};

// UIKit landscape safe-area insets: XR 44 / 0 / 44 / 21 pt, iPhone 16e (iPhone 14 body) 47 / 0 / 47 / 21 pt.
// SDL reports the notch inset on both sides (either landscape orientation).
const Device kDevices[] = {
    {"iPhone XR", 1792, 828, 2, 44, 0, 44, 21},
    {"iPhone 16e", 2532, 1170, 3, 47, 0, 47, 21},
};

const char* RoleName(Role r) {
  static const char* names[] = {"STICK", "DPAD", "BP", "FP", "BK", "FK", "BLOCK", "THROW", "FLIP", "TAG", "XRAY",
                                "BACK", "START"};
  return names[size_t(r)];
}

int g_failures = 0;
void Fail(const char* device, const char* mode, const std::string& what) {
  std::printf("FAIL [%s, %s] %s\n", device, mode, what.c_str());
  ++g_failures;
}

float Dist(const Placed& a, const Placed& b) { return std::hypot(a.x - b.x, a.y - b.y); }

}  // namespace

int main(int argc, char** argv) {
  std::string json = "{\n  \"devices\": [\n";
  bool first_device = true;
  for (const char* mode : {"both", "dpad", "joystick"}) {
    const bool both = std::string(mode) == "both";
    const bool show_dpad = both || std::string(mode) == "dpad";
    const bool show_stick = std::string(mode) != "dpad";
    for (const Device& d : kDevices) {
      const SafeArea safe{d.inset_l * d.scale, d.inset_t * d.scale, d.width - d.inset_r * d.scale,
                          d.height - d.inset_b * d.scale};
      Spec specs[size_t(Role::kCount)];
      const size_t n = DefaultSpecs(both, specs);
      std::vector<Placed> placed(n);
      std::vector<float> reach(n);
      std::vector<bool> shown(n);
      for (size_t i = 0; i < n; ++i) {
        const Spec& s = specs[i];
        placed[i] = Place(s.side, s.bottom, s.x / 1080.0f, s.y / 1080.0f, s.r / 1080.0f, d.height, 1.0f, safe);
        reach[i] = s.role == Role::kDpad ? (both ? kDpadReachBoth : kDpadReachAlone)
                   : s.role == Role::kStick ? 1.0f  // the resting circle (the stick floats; its hit area is the zone)
                                            : kButtonReach;
        shown[i] = s.role == Role::kDpad ? show_dpad : s.role == Role::kStick ? show_stick : true;
      }
      const float gap4 = 4 * d.scale;
      // 1, 4
      for (size_t i = 0; i < n; ++i) {
        if (!shown[i]) continue;
        const Placed& p = placed[i];
        if (p.x - p.r < safe.left - 0.5f || p.x + p.r > safe.right + 0.5f || p.y - p.r < safe.top - 0.5f ||
            p.y + p.r > safe.bottom + 0.5f) {
          Fail(d.name, mode, std::string(RoleName(specs[i].role)) + " leaves the safe area");
        }
        const float hit_pt = 2 * p.r * reach[i] / d.scale;
        if (specs[i].role != Role::kStick && hit_pt < 44.0f) {
          char buf[128];
          std::snprintf(buf, sizeof(buf), "%s hit circle %.1f pt across (< 44)", RoleName(specs[i].role), hit_pt);
          Fail(d.name, mode, buf);
        }
      }
      // 2, 3
      for (size_t i = 0; i < n; ++i) {
        for (size_t j = i + 1; j < n; ++j) {
          if (!shown[i] || !shown[j]) continue;
          const float dist = Dist(placed[i], placed[j]);
          if (dist < placed[i].r + placed[j].r + gap4) {
            Fail(d.name, mode, std::string("drawn ") + RoleName(specs[i].role) + " / " + RoleName(specs[j].role) +
                                   " closer than 4 pt");
          }
          if (dist < placed[i].r * reach[i] + placed[j].r * reach[j]) {
            Fail(d.name, mode, std::string("hit ") + RoleName(specs[i].role) + " / " + RoleName(specs[j].role) +
                                   " overlap");
          }
        }
      }
      // 5
      const float zone_right = std::max(safe.left + placed[0].r, kStickZone * d.width);
      for (size_t i = 0; i < n; ++i) {
        if (!show_stick || specs[i].side != Side::kRight) continue;
        if (placed[i].x - placed[i].r * reach[i] <= zone_right)
          Fail(d.name, mode, std::string(RoleName(specs[i].role)) + " reaches into the stick zone");
      }
      // 6
      size_t sweeps = 0, moved = 0;
      if (show_stick) {
        const Placed& dpad = placed[1];
        const float gap = kStickDpadGapUnits / 1080.0f * d.height;
        const float r = placed[0].r;
        for (float y = 0; y < d.height; y += 4) {
          for (float x = 0; x <= zone_right; x += 4) {
            bool claimed = false;
            for (size_t i = 1; i < n && !claimed; ++i) {
              if (shown[i] && std::hypot(x - placed[i].x, y - placed[i].y) <= placed[i].r * reach[i]) claimed = true;
            }
            if (claimed) continue;
            ++sweeps;
            float bx, by;
            DrawnStickBase(x, y, r, safe, show_dpad, dpad, gap, bx, by);
            if (bx != x || by != y) ++moved;
            if (bx - r < safe.left - 0.5f || bx + r > safe.right + 0.5f || by - r < safe.top - 0.5f ||
                by + r > safe.bottom + 0.5f) {
              char buf[128];
              std::snprintf(buf, sizeof(buf), "drawn stick base for (%.0f,%.0f) leaves the safe area", x, y);
              Fail(d.name, mode, buf);
              x = zone_right + 1;
              y = d.height;
            } else if (show_dpad && std::hypot(bx - dpad.x, by - dpad.y) < dpad.r + r + gap - 0.5f) {
              char buf[128];
              std::snprintf(buf, sizeof(buf), "drawn stick base for (%.0f,%.0f) touches the d-pad", x, y);
              Fail(d.name, mode, buf);
              x = zone_right + 1;
              y = d.height;
            }
          }
        }
      }
      // Report
      std::printf("[%s, %s] %gx%g px @%gx, safe area x %.0f..%.0f y %.0f..%.0f px; stick zone x < %.0f px; "
                  "%zu stick spawn points checked (%zu drawn moved off the d-pad / edge)\n",
                  d.name, mode, d.width, d.height, d.scale, safe.left, safe.right, safe.top, safe.bottom, zone_right,
                  sweeps, moved);
      if (!first_device) json += ",\n";
      first_device = false;
      char head[512];
      std::snprintf(head, sizeof(head),
                    "    {\"device\": \"%s\", \"mode\": \"%s\", \"width\": %g, \"height\": %g, \"scale\": %g, "
                    "\"safe\": [%.1f, %.1f, %.1f, %.1f], \"stick_zone_right\": %.1f, \"controls\": [\n",
                    d.name, mode, d.width, d.height, d.scale, safe.left, safe.top, safe.right, safe.bottom,
                    zone_right);
      json += head;
      bool first = true;
      for (size_t i = 0; i < n; ++i) {
        if (!shown[i]) continue;
        const Placed& p = placed[i];
        const float hr = p.r * reach[i];
        std::printf("    %-6s centre (%7.1f, %6.1f) px  r %6.1f px (%5.1f pt)  drawn rect [%7.1f %6.1f %7.1f %6.1f]  "
                    "hit r %6.1f px = %5.1f pt across\n",
                    RoleName(specs[i].role), p.x, p.y, p.r, p.r / d.scale, p.x - p.r, p.y - p.r, p.x + p.r, p.y + p.r,
                    hr, 2 * hr / d.scale);
        char line[384];
        std::snprintf(line, sizeof(line),
                      "%s      {\"role\": \"%s\", \"x\": %.1f, \"y\": %.1f, \"r\": %.1f, \"hit_r\": %.1f, "
                      "\"rect\": [%.1f, %.1f, %.1f, %.1f]}",
                      first ? "" : ",\n", RoleName(specs[i].role), p.x, p.y, p.r, hr, p.x - p.r, p.y - p.r,
                      p.x + p.r, p.y + p.r);
        json += line;
        first = false;
      }
      json += "\n    ]}";
    }
  }
  json += "\n  ]\n}\n";
  if (argc > 1) {
    if (FILE* f = std::fopen(argv[1], "w")) {
      std::fputs(json.c_str(), f);
      std::fclose(f);
    }
  }
  std::printf(g_failures ? "%d check(s) FAILED\n" : "all checks passed\n", g_failures);
  return g_failures ? 1 : 0;
}
