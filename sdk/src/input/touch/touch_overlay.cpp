/**
 * @file        input/touch/touch_overlay.cpp
 * @brief       Draws the on-screen pad over the game
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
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
}  // namespace

void TouchOverlayDialog::OnDraw(ImGuiIO& io) {
  auto& pad = TouchControls::Get();
  pad.Layout(io.DisplaySize.x, io.DisplaySize.y);
  const auto items = pad.DrawItems();
  if (items.empty()) {
    return;
  }
  // The foreground list needs no window, so the pad never takes focus or input from the game or the menus.
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  const float a = pad.Opacity();
  const ImU32 fill = Rgba(0.1f, 0.1f, 0.1f, a * 0.6f);
  const ImU32 fill_on = Rgba(0.9f, 0.9f, 0.9f, std::min(1.0f, a * 1.4f));
  const ImU32 ring = Rgba(1.0f, 1.0f, 1.0f, a);
  const ImU32 text = Rgba(1.0f, 1.0f, 1.0f, std::min(1.0f, a * 1.8f));
  for (const DrawItem& d : items) {
    const ImVec2 c(d.x, d.y);
    switch (d.kind) {
      case ControlKind::kStick:
        dl->AddCircleFilled(c, d.radius, fill, 48);
        dl->AddCircle(c, d.radius, ring, 48, 2.0f);
        dl->AddCircleFilled(ImVec2(d.knob_x, d.knob_y), d.radius * 0.45f, d.pressed ? fill_on : ring, 32);
        break;
      case ControlKind::kDpad: {
        const float arm = d.radius, w = d.radius * 0.36f;
        struct Arm { uint16_t bit; ImVec2 a, b; } arms[] = {
            {X_INPUT_GAMEPAD_DPAD_UP, ImVec2(d.x - w, d.y - arm), ImVec2(d.x + w, d.y - w)},
            {X_INPUT_GAMEPAD_DPAD_DOWN, ImVec2(d.x - w, d.y + w), ImVec2(d.x + w, d.y + arm)},
            {X_INPUT_GAMEPAD_DPAD_LEFT, ImVec2(d.x - arm, d.y - w), ImVec2(d.x - w, d.y + w)},
            {X_INPUT_GAMEPAD_DPAD_RIGHT, ImVec2(d.x + w, d.y - w), ImVec2(d.x + arm, d.y + w)},
        };
        dl->AddRectFilled(ImVec2(d.x - w, d.y - w), ImVec2(d.x + w, d.y + w), fill);
        for (const auto& r : arms) {
          dl->AddRectFilled(r.a, r.b, (d.dpad_bits & r.bit) ? fill_on : fill, 4.0f);
          dl->AddRect(r.a, r.b, ring, 4.0f, 0, 1.5f);
        }
        break;
      }
      case ControlKind::kButton:
      case ControlKind::kSequence:
      case ControlKind::kFlip: {
        if (d.kind == ControlKind::kSequence) {
          dl->AddRectFilled(ImVec2(d.x - d.radius * 1.3f, d.y - d.radius), ImVec2(d.x + d.radius * 1.3f, d.y + d.radius),
                            d.pressed ? fill_on : fill, d.radius * 0.5f);
          dl->AddRect(ImVec2(d.x - d.radius * 1.3f, d.y - d.radius), ImVec2(d.x + d.radius * 1.3f, d.y + d.radius), ring,
                      d.radius * 0.5f, 0, 2.0f);
        } else {
          dl->AddCircleFilled(c, d.radius, d.pressed ? fill_on : fill, 32);
          dl->AddCircle(c, d.radius, ring, 32, 2.0f);
        }
        if (!d.label.empty()) {
          // Long labels (macros, move names) shrink to fit the control.
          ImFont* font = ImGui::GetFont();
          float size = std::max(12.0f, d.radius * 0.75f);
          ImVec2 ts = font->CalcTextSizeA(size, 1e9f, 0.0f, d.label.c_str());
          if (ts.x > d.radius * 1.8f) {
            size = std::max(10.0f, size * d.radius * 1.8f / ts.x);
            ts = font->CalcTextSizeA(size, 1e9f, 0.0f, d.label.c_str());
          }
          dl->AddText(font, size, ImVec2(d.x - ts.x * 0.5f, d.y - ts.y * 0.5f), text, d.label.c_str());
        }
        break;
      }
    }
  }
}

}  // namespace rex::input::touch
