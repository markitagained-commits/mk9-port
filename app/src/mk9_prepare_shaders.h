// ios-port (build 9): the "Preparing shaders" step between the launcher and the game.
//
// After Play, the renderer starts (device, swapchain, pipeline lists) and every listed graphics pipeline (this
// device's renut_pipeline_list plus the shipped renut_pipeline_seed) is built on all cores while a progress screen
// shows the real count (built / total, from the jobs themselves). Then the game starts. On the 3 GB XR, pipelines stay
// built only while the OS reports enough memory left for the game (mk9_prepare_keep_free_mb); the rest are compiled
// into the driver's / Metal's caches and released. The total, the time and the memory go into logs/perf.txt.
// mk9_prepare_shaders turns it on (the iOS defaults do).
#pragma once

#include <functional>

namespace rex::ui {
class ImGuiDrawer;
}

namespace mk9::prepare {

bool Enabled();
// UI thread, after the renderer started. 'done' runs on a worker thread when every pipeline is built.
void Start(rex::ui::ImGuiDrawer* drawer, std::function<void()> done);
// UI thread: the screen goes.
void Finish();

}  // namespace mk9::prepare
