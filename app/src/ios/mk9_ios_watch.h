// ios-port (build 9): the 1 s watcher (mk9_ios_watch.mm).
//
// Once a second, on a thread that otherwise sleeps: the memory footprint and what iOS still allows
// (os_proc_available_memory), the thermal state, CPU use per thread (task_threads / THREAD_EXTENDED_INFO), presents
// and game frames per second, and the app's phase are written to logs/breadcrumb.txt. When the app dies (jetsam,
// watchdog, a crash) the file keeps the last second; the next launch reports it in logs/perf.txt and
// logs/previous_run.txt. Thermal state changes, app lifecycle (banner / call / background), audio session
// interruptions, screen capture and memory warnings are logged to perf.txt with the frame cost at that moment.
// MetricKit's crash / exit reports (delivered by iOS at a later launch) are saved to logs/metrickit_*.json with a
// summary line in perf.txt.
#pragma once

#include <cstdint>

namespace mk9::ios::watch {

// Once, after the renderer started (mk9_app.h). Reports the previous run, then starts the thread and the observers.
void Start();

struct Live {
  int cpu_total_pct = -1;        // all threads, % of one core (600 = all 6 cores of an A12 / A18 busy)
  char top_threads[112] = "";    // the three busiest: "render 61% game 48% ..."
  float presents_per_s = 0;      // swap chain presents a second
  float game_fps = 0;            // the game's own frames a second (content)
  const char *thermal = "?";     // NSProcessInfo.thermalState: nominal / fair / serious / critical
  int footprint_mb = -1;         // what jetsam counts (phys_footprint)
  int available_mb = -1;         // os_proc_available_memory: left before the app's limit
};
// The last second's values (any thread; a copy).
Live Get();

}  // namespace mk9::ios::watch
