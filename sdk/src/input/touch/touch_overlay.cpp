/**
 * @file        input/touch/touch_overlay.cpp
 * @brief       Draws the on-screen pad over the game
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * Cost per frame: a fixed DrawList copy under the pad's mutex (no allocation) and ~12 circles + labels into ImGui's
 * foreground draw list (vertex data only; the font atlas is built once, no texture upload per frame). The pad lays
 * out in window physical pixels; ImGui draws in logical pixels (physical * medium DPI / DPI), so everything is
 * scaled by DisplaySize / layout width here. The overlay covers the whole window, independent of the game's
 * viewport (controls may sit in the pillarbox bars).
 */

#include <rex/input/touch/touch_overlay.h>

#include <algorithm>

#include <imgui.h>

#include <rex/input/input.h>
#include <rex/input/touch/touch_controls.h>

namespace rex::input::touch {

TouchOverlayDialog::TouchOverlayDialog(rex::ui::ImGuiDrawer* imgui_drawer)
    : ImGuiDialog(imgui_drawer) {}

TouchOverlayDialog::~TouchOverlayDialog() = default;

namespace {
ImU32 Rgba(float r, float g, float b, float a) {
  return ImGui::GetColorU32(ImVec4(r, g, b, std::clamp(a, 0.0f, 1.0f)));
}
ImU32 Accent(uint32_t rgb, float a) {
  if (!rgb) return Rgba(1, 1, 1, a);
  return Rgba(float((rgb >> 16) & 0xFF) / 255.0f, float((rgb >> 8) & 0xFF) / 255.0f, float(rgb & 0xFF) / 255.0f, a);
}
void Label(ImDrawList* dl, float size, ImVec2 centre, ImU32 color, ImU32 shadow, const char* text, float max_w) {
  ImFont* font = ImGui::GetFont();
  ImVec2 ts = font->CalcTextSizeA(size, 1e9f, 0.0f, text);
  if (ts.x > max_w && ts.x > 0) {
    size = std::max(8.0f, size * max_w / ts.x);
    ts = font->CalcTextSizeA(size, 1e9f, 0.0f, text);
  }
  const ImVec2 p(centre.x - ts.x * 0.5f, centre.y - ts.y * 0.5f);
  dl->AddText(font, size, ImVec2(p.x + 1, p.y + 1), shadow, text);
  dl->AddText(font, size, p, color, text);
}
}  // namespace

void TouchOverlayDialog::OnDraw(ImGuiIO& io) {
  auto& pad = TouchControls::Get();
  if (!pad.HasLayout()) {
    // No window event reached the driver yet: lay out over the whole ImGui display (no insets known).
    pad.Layout(io.DisplaySize.x, io.DisplaySize.y);
  }
  static DrawList list;  // drawn on the UI thread only; reused, no per-frame allocation
  pad.DrawItems(list);
  if (!list.count) {
    return;
  }
  const float layout_w = pad.LayoutWidth();
  const float k = layout_w > 0 ? io.DisplaySize.x / layout_w : 1.0f;  // physical pixels -> ImGui units
  // The foreground list needs no window, so the pad never takes focus or input from the game or the menus.
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  const float a = pad.Opacity();
  const ImU32 fill = Rgba(0.08f, 0.08f, 0.08f, a * 0.55f);
  const ImU32 fill_on = Rgba(1.0f, 1.0f, 1.0f, std::min(1.0f, a * 1.1f));
  const ImU32 ring = Rgba(1.0f, 1.0f, 1.0f, std::min(1.0f, a * 1.2f));
  const ImU32 ring_on = Rgba(1.0f, 1.0f, 1.0f, std::min(1.0f, a * 2.0f));
  const ImU32 shadow = Rgba(0, 0, 0, std::min(1.0f, a * 1.5f));
  const float line = std::max(1.5f, 2.5f * k);
  for (size_t i = 0; i < list.count; ++i) {
    const DrawItem& d = list.items[i];
    const ImVec2 c(d.x * k, d.y * k);
    const float r = d.radius * k;
    switch (d.kind) {
      case ControlKind::kFloatStick: {
        const float fade = d.idle ? 0.45f : 1.0f;
        dl->AddCircleFilled(c, r, Rgba(0.08f, 0.08f, 0.08f, a * 0.45f * fade), 40);
        dl->AddCircle(c, r, Rgba(1, 1, 1, std::min(1.0f, a * 1.2f) * fade), 40, line);
        dl->AddCircle(c, r * 0.15f, Rgba(1, 1, 1, a * 0.6f * fade), 16, 1.0f);  // dead zone
        if (!d.idle && d.dpad_bits) {
          // The held 8-way direction: a short bright arc tick on the rim.
          const float dx = (d.dpad_bits & X_INPUT_GAMEPAD_DPAD_RIGHT) ? 1.0f
                           : (d.dpad_bits & X_INPUT_GAMEPAD_DPAD_LEFT) ? -1.0f : 0.0f;
          const float dy = (d.dpad_bits & X_INPUT_GAMEPAD_DPAD_DOWN) ? 1.0f
                           : (d.dpad_bits & X_INPUT_GAMEPAD_DPAD_UP) ? -1.0f : 0.0f;
          const float n = (dx && dy) ? 0.7071f : 1.0f;
          dl->AddCircleFilled(ImVec2(c.x + dx * n * r, c.y + dy * n * r), r * 0.12f, ring_on, 16);
        }
        dl->AddCircleFilled(ImVec2(d.knob_x * k, d.knob_y * k), r * 0.42f,
                            d.idle ? Rgba(1, 1, 1, a * 0.35f) : fill_on, 32);
        break;
      }
      case ControlKind::kStick:
        dl->AddCircleFilled(c, r, fill, 40);
        dl->AddCircle(c, r, ring, 40, line);
        dl->AddCircleFilled(ImVec2(d.knob_x * k, d.knob_y * k), r * 0.45f, d.pressed ? fill_on : ring, 32);
        break;
      case ControlKind::kDpad: {
        // ios-port (build 9): the buttons' style (dark translucent fill, white ring, white fill when held), a faint
        // disc behind the cross so the 8-way area reads as one control, the held arms lit (a diagonal lights both of
        // its arms plus a dot in the corner between them), the ring brighter while a finger is on it.
        const float arm = r, w = r * 0.36f, round = std::max(3.0f, w * 0.35f);
        dl->AddCircleFilled(c, r * 1.02f, Rgba(0.08f, 0.08f, 0.08f, a * (d.pressed ? 0.40f : 0.28f)), 48);
        dl->AddCircle(c, r * 1.02f, d.pressed ? ring_on : Rgba(1, 1, 1, a * 0.55f), 48, line * 0.8f);
        struct Arm { uint16_t bit; ImVec2 a, b; } arms[] = {
            {X_INPUT_GAMEPAD_DPAD_UP, ImVec2(c.x - w, c.y - arm * 0.92f), ImVec2(c.x + w, c.y - w)},
            {X_INPUT_GAMEPAD_DPAD_DOWN, ImVec2(c.x - w, c.y + w), ImVec2(c.x + w, c.y + arm * 0.92f)},
            {X_INPUT_GAMEPAD_DPAD_LEFT, ImVec2(c.x - arm * 0.92f, c.y - w), ImVec2(c.x - w, c.y + w)},
            {X_INPUT_GAMEPAD_DPAD_RIGHT, ImVec2(c.x + w, c.y - w), ImVec2(c.x + arm * 0.92f, c.y + w)},
        };
        dl->AddRectFilled(ImVec2(c.x - w, c.y - w), ImVec2(c.x + w, c.y + w), fill);
        for (const auto& ar : arms) {
          const bool on = (d.dpad_bits & ar.bit) != 0;
          dl->AddRectFilled(ar.a, ar.b, on ? fill_on : fill, round);
          dl->AddRect(ar.a, ar.b, on ? ring_on : ring, round, 0, on ? line * 1.4f : line * 0.7f);
        }
        const bool horiz = (d.dpad_bits & (X_INPUT_GAMEPAD_DPAD_LEFT | X_INPUT_GAMEPAD_DPAD_RIGHT)) != 0;
        const bool vert = (d.dpad_bits & (X_INPUT_GAMEPAD_DPAD_UP | X_INPUT_GAMEPAD_DPAD_DOWN)) != 0;
        if (horiz && vert) {
          const float sx = (d.dpad_bits & X_INPUT_GAMEPAD_DPAD_RIGHT) ? 1.0f : -1.0f;
          const float sy = (d.dpad_bits & X_INPUT_GAMEPAD_DPAD_DOWN) ? 1.0f : -1.0f;
          dl->AddCircleFilled(ImVec2(c.x + sx * r * 0.58f, c.y + sy * r * 0.58f), w * 0.55f, fill_on, 20);
        }
        dl->AddCircleFilled(c, w * 0.45f, Rgba(1, 1, 1, a * (d.pressed ? 0.9f : 0.35f)), 20);  // hub / dead zone
        break;
      }
      case ControlKind::kButton:
      case ControlKind::kSequence:
      case ControlKind::kFlip: {
        if (d.kind == ControlKind::kSequence) {
          const ImVec2 p0(c.x - r * 1.3f, c.y - r), p1(c.x + r * 1.3f, c.y + r);
          dl->AddRectFilled(p0, p1, d.pressed ? fill_on : fill, r * 0.5f);
          dl->AddRect(p0, p1, d.pressed ? ring_on : ring, r * 0.5f, 0, line);
        } else {
          dl->AddCircleFilled(c, r, d.pressed ? fill_on : fill, 36);
          dl->AddCircle(c, r, d.pressed ? ring_on : ring, 36, d.pressed ? line * 1.5f : line);
        }
        const float ta = std::min(1.0f, a * 2.0f);
        const ImU32 text = d.pressed ? Rgba(0.05f, 0.05f, 0.05f, ta) : Accent(d.accent, ta);
        const ImU32 sub = d.pressed ? Rgba(0.05f, 0.05f, 0.05f, ta) : Rgba(1, 1, 1, ta * 0.85f);
        const bool has_sub = d.sublabel && d.sublabel[0];
        if (d.label && d.label[0]) {
          Label(dl, std::max(10.0f, r * (has_sub ? 0.62f : 0.55f)), ImVec2(c.x, has_sub ? c.y - r * 0.2f : c.y), text,
                shadow, d.label, r * 1.6f);
        }
        if (has_sub) {
          Label(dl, std::max(8.0f, r * 0.32f), ImVec2(c.x, c.y + r * 0.42f), sub, shadow, d.sublabel, r * 1.5f);
        }
        break;
      }
    }
  }
}

}  // namespace rex::input::touch
