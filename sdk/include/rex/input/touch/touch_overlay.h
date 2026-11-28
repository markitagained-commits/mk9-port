/**
 * @file        rex/input/touch/touch_overlay.h
 * @brief       Draws the on-screen pad over the game (ImGui, semi-transparent)
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <rex/ui/imgui_dialog.h>

namespace rex::input::touch {

/// Always-on dialog: draws nothing while the pad is hidden (controller connected or touch_controls = off),
/// takes no input itself (the TouchInputDriver gets the fingers from the window).
class TouchOverlayDialog final : public rex::ui::ImGuiDialog {
 public:
  explicit TouchOverlayDialog(rex::ui::ImGuiDrawer* imgui_drawer);
  ~TouchOverlayDialog() override;

 protected:
  void OnDraw(ImGuiIO& io) override;
};

}  // namespace rex::input::touch
