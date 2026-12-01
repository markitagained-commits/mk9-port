/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#pragma once

#include <atomic>
#include <mutex>
#include <queue>
#include <stack>
#include <thread>
#include <vector>

#include <rex/audio/audio_driver.h>
#include <rex/thread.h>

#include <SDL3/SDL.h>

namespace rex::audio::sdl {

/// ios-port (build 7): run totals of the SDL output, for the profiler (perf.txt) and the performance overlay.
struct OutputStats {
  uint64_t frames_data = 0;     ///< game frames (256 samples) handed to the device
  uint64_t frames_silence = 0;  ///< frames of silence the device got because no game frame was queued (underruns),
                                ///< counted from the first game frame on (build 9)
  uint64_t frames_startup_silence = 0;  ///< silence before the game's first audio frame (boot, launcher): not underruns
  uint64_t pump_catchups = 0;   ///< audio_sdl_pump: extra requests made for ticks the pump woke up late for
  uint64_t callbacks = 0;       ///< device callbacks
  uint32_t max_frames_per_callback = 0;  ///< most game frames one callback asked for
  uint64_t pump_drops = 0;      ///< audio_sdl_pump: frames dropped while the device was not consuming
  uint32_t device_sample_frames = 0;  ///< the device's buffer size in sample frames (0: unknown)
  uint32_t device_freq = 0;
};
OutputStats GetOutputStats();
/// build 9 (iOS): pause / resume the output device (the app went inactive / came back). The pump keeps the game's
/// audio clock running meanwhile (frames beyond its queue are dropped, no backlog on resume). Any thread.
void SetOutputPaused(bool paused);

class SDLAudioDriver : public AudioDriver {
 public:
  SDLAudioDriver(memory::Memory* memory, rex::thread::Semaphore* semaphore);
  ~SDLAudioDriver() override;

  bool Initialize();
  void SubmitFrame(uint32_t frame_ptr) override;
  void Shutdown();

 protected:
  static void SDLCallback(void* userdata, SDL_AudioStream* stream, int additional_amount,
                          int total_amount);

  rex::thread::Semaphore* semaphore_ = nullptr;

  SDL_AudioStream* sdl_stream_ = nullptr;
  bool sdl_initialized_ = false;
  uint8_t sdl_device_channels_ = 0;

  static const uint32_t frame_frequency_ = 48000;
  static const uint32_t frame_channels_ = 6;
  static const uint32_t channel_samples_ = 256;
  static const uint32_t frame_samples_ = frame_channels_ * channel_samples_;
  static const uint32_t frame_size_ = sizeof(float) * frame_samples_;
  std::queue<float*> frames_queued_ = {};
  std::stack<float*> frames_unused_ = {};
  std::mutex frames_mutex_ = {};
  // Diagnostic audio_sdl_burst_frames: already converted samples from the last burst still to be
  // delivered to SDL. Only SDL's audio thread uses them.
  std::vector<float> burst_ = {};
  size_t read_burst_ = 0;
  // Diagnostic audio_sdl_pump: a thread that requests a frame every 5.333 ms while the queue holds at
  // most 6, like the Switch driver's pump; with it, SDL does not release the semaphore when consuming.
  void Pump();
  std::thread pump_ = {};
  std::atomic<bool> active_pump_{false};
};

}  // namespace rex::audio::sdl
