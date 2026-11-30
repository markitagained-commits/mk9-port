// ios-port (build 7): the on-screen performance overlay (mk9_perf_overlay; see mk9_perf_overlay.mm).
#pragma once

#include <memory>

#include <rex/ui/imgui_dialog.h>

namespace mk9::ios {
// The overlay, or null when mk9_perf_overlay is false. Create it with the other ImGui dialogs (OnCreateDialogs).
std::unique_ptr<rex::ui::ImGuiDialog> CreatePerfOverlay(rex::ui::ImGuiDrawer* drawer);
}  // namespace mk9::ios
