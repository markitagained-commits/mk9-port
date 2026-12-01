/**
 * @file    gpu/backend/gpu_profile.cpp
 */
#include "renut_engine/gpu/backend/gpu_profile.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <fmt/format.h>
#include <plume_render_interface.h>
#include <rex/cvar.h>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/perf/mk9_perf.h"  // android-port (vc13): the tester profiler turns the breakdown on

REXCVAR_DEFINE_DOUBLE(renut_gpu_profile, 0.0, "Nuts&Bolts/Debug",
                      "Every this many seconds, log the GPU's time per frame by kind of work "
                      "(draws per target, resolves, mip levels, present). 0 = off.");
// banjo-nx (package 28b): the passes split by pixel shader (render/draw.cpp, ShaderProfileLabel), more lines.
REXCVAR_DECLARE(bool, banjo_renut_diag_gpu_shaders);

namespace renut::gpu::gpu_profile {

bool g_recording_timed = false;

namespace {

// Timestamps one frame may write; past them its work stays with the last
// kind marked.
constexpr uint32_t kMaxMarks = 2048;
constexpr uint32_t kEndOfList = 0;  // a list's last timestamp: no span follows
constexpr uint32_t kOther = 1;      // a list's start, before any kind is marked

struct Slot {
  std::unique_ptr<plume::RenderQueryPool> pool;
  bool open = false;    // the slot's frame has begun recording
  bool active = false;  // ... and is profiled
  uint32_t count = 0;
  uint32_t list = 0;
  uint32_t current = kEndOfList;
  std::array<uint32_t, kMaxMarks> labels{};
  std::array<uint32_t, kMaxMarks> lists{};
};
std::array<Slot, kFramesInFlight> g_slots;

std::vector<std::string> g_names = {"(list end)", "other"};
std::unordered_map<std::string, uint32_t> g_ids = {{"(list end)", kEndOfList}, {"other", kOther}};

// Since the last report: GPU nanoseconds per kind, and frames.
std::vector<uint64_t> g_totals;
std::vector<uint64_t> g_draws;  // banjo-nx (package 28b): draws per kind (CountDraw)
std::vector<uint64_t> g_draws_frame;  // android-port (vc13): draws per kind recorded since the last Collect
uint64_t g_frames = 0;
std::chrono::steady_clock::time_point g_last_report = std::chrono::steady_clock::now();

// android-port (tester vc13): the same spans for the profiler's perf.txt window (5 s) and the overlay (1 s), taken by
// another thread (TakeWindow): their own totals, under a mutex.
struct Window {
  std::vector<uint64_t> ns;
  std::vector<uint64_t> draws;
  uint64_t frames = 0;
};
std::mutex g_window_mutex;
Window g_windows[2];  // 0: perf.txt window, 1: overlay
std::vector<std::string> g_names_copy;  // g_names as of the last Collect (read under g_window_mutex)

bool Wanted(VideoState &s) {
  return (REXCVAR_GET(renut_gpu_profile) > 0.0 || mk9::perf::Running()) && s.device->getCapabilities().queryPools;
}

void Write(VideoState &s, Slot &slot, uint32_t label) {
  s.command_list->writeTimestamp(slot.pool.get(), slot.count);
  slot.labels[slot.count] = label;
  slot.lists[slot.count] = slot.list;
  ++slot.count;
  slot.current = label;
}

void Report(double interval) {
  const auto now = std::chrono::steady_clock::now();
  if (std::chrono::duration<double>(now - g_last_report).count() < interval || !g_frames)
    return;
  g_last_report = now;
  std::vector<std::pair<uint64_t, uint32_t>> kinds;
  uint64_t total = 0;
  for (uint32_t i = 0; i < g_totals.size(); ++i) {
    if (g_totals[i]) {
      kinds.emplace_back(g_totals[i], i);
      total += g_totals[i];
    }
  }
  std::sort(kinds.rbegin(), kinds.rend());
  const double per_frame = 1e6 * double(g_frames);
  std::string lines;
  const size_t shown = REXCVAR_GET(banjo_renut_diag_gpu_shaders) ? 60 : 24;
  for (size_t i = 0; i < kinds.size() && i < shown; ++i) {
    const uint32_t k = kinds[i].second;
    const uint64_t draws = k < g_draws.size() ? g_draws[k] : 0;
    lines += fmt::format("\n  {:7.3f} ms  {}", double(kinds[i].first) / per_frame, g_names[k]);
    if (draws)
      lines += fmt::format("  ({:.1f} draws a frame)", double(draws) / double(g_frames));
  }
  RGPU_INFO("GPU profile: {:.3f} ms per frame over {} frames{}", double(total) / per_frame,
            g_frames, lines);
  std::fill(g_totals.begin(), g_totals.end(), 0);
  std::fill(g_draws.begin(), g_draws.end(), 0);
  g_frames = 0;
}

} // namespace

uint32_t Label(std::string_view name) {
  auto it = g_ids.find(std::string(name));
  if (it != g_ids.end())
    return it->second;
  const uint32_t id = uint32_t(g_names.size());
  g_names.emplace_back(name);
  g_ids.emplace(std::string(name), id);
  return id;
}

std::string_view Name(uint32_t label) {
  return label < g_names.size() ? std::string_view(g_names[label]) : std::string_view("?");
}

void CountDraw(VideoState &s, uint32_t label) {
  // Counted when recorded; reported with the frames the GPU profile collected (both every frame).
  if (!g_slots[s.frame].active)
    return;
  if (g_draws.size() <= label)
    g_draws.resize(label + 1);
  ++g_draws[label];
  if (g_draws_frame.size() <= label)
    g_draws_frame.resize(label + 1);
  ++g_draws_frame[label];
}

void Mark(VideoState &s, uint32_t label) {
  Slot &slot = g_slots[s.frame];
  if (!slot.active || !s.command_list || label == slot.current || slot.count + 2 >= kMaxMarks)
    return;
  Write(s, slot, label);
}

void BeginList(VideoState &s) {
  Slot &slot = g_slots[s.frame];
  if (!slot.open) {
    slot.open = true;
    slot.count = 0;
    slot.list = 0;
    slot.active = Wanted(s);
    // banjo-nx (2026-10-19, GPU): with the per-shader breakdown (a timestamp at nearly every draw), one frame in
    // kShaderSample is timed; the report's averages are over the timed frames (draws are counted in them only).
    static uint32_t frames_seen = 0;
    constexpr uint32_t kShaderSample = 4;
    if (slot.active && REXCVAR_GET(banjo_renut_diag_gpu_shaders) && (frames_seen++ % kShaderSample) != 0)
      slot.active = false;
    if (slot.active && !slot.pool) {
      slot.pool = s.device->createQueryPool(kMaxMarks);
      slot.active = slot.pool != nullptr;
    }
    // Vulkan queries are reset before they are written again.
    if (slot.active)
      s.command_list->resetQueryPool(slot.pool.get(), 0, kMaxMarks);
  }
  g_recording_timed = slot.active;  // banjo-nx (2026-10-19, render-thread proposal 7)
  if (slot.active && slot.count + 2 < kMaxMarks)
    Write(s, slot, kOther);
}

void EndList(VideoState &s, bool last_in_frame) {
  Slot &slot = g_slots[s.frame];
  if (!slot.active || !s.command_list)
    return;
  if (slot.count < kMaxMarks)
    Write(s, slot, kEndOfList);
  ++slot.list;
  // Vulkan returns no results while any query of the pool is unwritten.
  // banjo-nx (package 28b): unless the pool reads only the written ones (plume's queryResults(count)).
  if (last_in_frame && IsVulkan() && !slot.pool->partialResults()) {
    for (uint32_t i = slot.count; i < kMaxMarks; ++i)
      s.command_list->writeTimestamp(slot.pool.get(), i);
  }
}

void Collect(VideoState &s, uint32_t index) {
  (void)s;
  Slot &slot = g_slots[index];
  const bool active = slot.active && slot.count > 1;
  slot.open = false;
  slot.active = false;
  if (!active)
    return;
  slot.pool->queryResults(slot.count);  // banjo-nx: the written ones only, where the backend can
  const uint64_t *ns = slot.pool->getResults();
  if (g_totals.size() < g_names.size())
    g_totals.resize(g_names.size());
  {
    std::lock_guard lock(g_window_mutex);
    if (g_names_copy.size() != g_names.size())
      g_names_copy = g_names;
    for (Window &w : g_windows) {
      if (w.ns.size() < g_names.size())
        w.ns.resize(g_names.size());
      ++w.frames;
    }
    for (uint32_t i = 0; i + 1 < slot.count; ++i) {
      if (slot.labels[i] == kEndOfList || slot.lists[i] != slot.lists[i + 1] || ns[i + 1] <= ns[i] ||
          ns[i] == 0 || ns[i + 1] - ns[i] > 1000000000ull)  // vc13: unavailable / stale queries left out
        continue;
      g_totals[slot.labels[i]] += ns[i + 1] - ns[i];
      for (Window &w : g_windows)
        w.ns[slot.labels[i]] += ns[i + 1] - ns[i];
    }
    for (Window &w : g_windows) {
      if (w.draws.size() < g_draws_frame.size())
        w.draws.resize(g_draws_frame.size());
      for (size_t k = 0; k < g_draws_frame.size(); ++k)
        w.draws[k] += g_draws_frame[k];
    }
  }
  std::fill(g_draws_frame.begin(), g_draws_frame.end(), 0);
  ++g_frames;
  if (REXCVAR_GET(renut_gpu_profile) > 0.0)
    Report(REXCVAR_GET(renut_gpu_profile));
  else {
    std::fill(g_totals.begin(), g_totals.end(), 0);
    std::fill(g_draws.begin(), g_draws.end(), 0);
    g_frames = 0;
  }
}

std::vector<KindTime> TakeWindow(bool overlay, uint32_t max, uint64_t *frames_out) {
  std::vector<KindTime> out;
  uint64_t frames = 0;
  {
    std::lock_guard lock(g_window_mutex);
    Window &w = g_windows[overlay ? 1 : 0];
    frames = w.frames;
    if (frames) {
      for (size_t k = 0; k < w.ns.size() && k < g_names_copy.size(); ++k) {
        if (!w.ns[k])
          continue;
        out.push_back({g_names_copy[k], double(w.ns[k]) / 1e6 / double(frames),
                       k < w.draws.size() ? double(w.draws[k]) / double(frames) : 0.0});
      }
    }
    std::fill(w.ns.begin(), w.ns.end(), 0);
    std::fill(w.draws.begin(), w.draws.end(), 0);
    w.frames = 0;
  }
  std::sort(out.begin(), out.end(), [](const KindTime &a, const KindTime &b) { return a.ms > b.ms; });
  if (out.size() > max)
    out.resize(max);
  if (frames_out)
    *frames_out = frames;
  return out;
}

} // namespace renut::gpu::gpu_profile
