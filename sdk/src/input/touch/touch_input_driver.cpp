/**
 * @file        input/touch/touch_input_driver.cpp
 * @brief       Input driver of the on-screen pad
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/input/touch/touch_input_driver.h>

#include <cstring>

#include <SDL3/SDL.h>

#include <rex/chrono/clock.h>
#include <rex/filesystem.h>
#include <rex/input/touch/touch_controls.h>
#include <rex/logging.h>
#include <rex/platform.h>
#include <rex/ui/ui_event.h>
#include <rex/ui/virtual_key.h>

#if REX_PLATFORM_ANDROID
#include <jni.h>
#endif

namespace rex::input::touch {

namespace {
constexpr DeviceId kTouchDevice = static_cast<DeviceId>(0x544F5543);  // "TOUC"

// SDL finger ids are 64-bit; the pad only needs them distinct among the fingers down at once. Same folding as
// WindowSDL::HandleTouchEvent, so both paths name a finger alike.
uint32_t FoldFinger(SDL_FingerID id) { return uint32_t(uint64_t(id) ^ (uint64_t(id) >> 32)); }

// Window size and safe area (display cut-out, system bars and gesture insets: SDL's Android inset report) in
// physical pixels, into the pad's layout.
void LayoutFromSDLWindow(SDL_Window* window) {
  if (!window) return;
  int pw = 0, ph = 0, ww = 0, wh = 0;
  if (!SDL_GetWindowSizeInPixels(window, &pw, &ph) || pw <= 0 || ph <= 0) return;
  if (!SDL_GetWindowSize(window, &ww, &wh) || ww <= 0 || wh <= 0) {
    ww = pw;
    wh = ph;
  }
  const float sx = float(pw) / float(ww), sy = float(ph) / float(wh);
  SDL_Rect safe{0, 0, ww, wh};
  if (!SDL_GetWindowSafeArea(window, &safe) || safe.w <= 0 || safe.h <= 0) safe = SDL_Rect{0, 0, ww, wh};
  const float l = float(safe.x) * sx, t = float(safe.y) * sy;
  const float r = float(ww - safe.x - safe.w) * sx, b = float(wh - safe.y - safe.h) * sy;
  TouchControls::Get().Layout(float(pw), float(ph), l, t, r, b);
}

// SDL event watch: runs on the thread that delivers the event, before it is queued (Android: the Java UI thread,
// inside onTouch), so the pad state the game polls is current immediately, not after the next pump of the queue.
bool SDLCALL TouchEventWatch(void* /*userdata*/, SDL_Event* event) {
  switch (event->type) {
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_MOTION:
    case SDL_EVENT_FINGER_CANCELED: {
      auto& pad = TouchControls::Get();
      if (!pad.HasLayout()) {
        LayoutFromSDLWindow(SDL_GetWindowFromID(event->tfinger.windowID));
      }
      // Normalized [0, 1] -> physical pixels of the layout (the pad lays out in the window's pixel size).
      int pw = 0, ph = 0;
      SDL_Window* window = SDL_GetWindowFromID(event->tfinger.windowID);
      if (!window || !SDL_GetWindowSizeInPixels(window, &pw, &ph) || pw <= 0 || ph <= 0) break;
      int action = 3;
      if (event->type == SDL_EVENT_FINGER_DOWN) action = 0;
      else if (event->type == SDL_EVENT_FINGER_UP) action = 1;
      else if (event->type == SDL_EVENT_FINGER_CANCELED) action = 2;
      pad.HandleTouch(FoldFinger(event->tfinger.fingerID), action, event->tfinger.x * float(pw),
                      event->tfinger.y * float(ph));
      break;
    }
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_SAFE_AREA_CHANGED:
      LayoutFromSDLWindow(SDL_GetWindowFromID(event->window.windowID));
      break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
    case SDL_EVENT_WILL_ENTER_BACKGROUND:
      TouchControls::Get().ReleaseAll();
      break;
    default:
      break;
  }
  return true;  // the event is queued as usual (the window path only marks pad fingers handled)
}
}  // namespace

TouchInputDriver::TouchInputDriver(rex::ui::Window* window, size_t window_z_order)
    : InputDriver(window, window_z_order) {}

TouchInputDriver::~TouchInputDriver() {
  if (watch_installed_) SDL_RemoveEventWatch(TouchEventWatch, this);
  Detach();
}

#if REX_PLATFORM_ANDROID
namespace {
// Haptic tick through the activity: android/app/.../MK9Activity.performHapticTick() (View.performHapticFeedback,
// no VIBRATE permission, follows the system's touch-feedback setting). One JNI call per press, on SDL's event
// thread, which is attached to the VM. An activity without the method just gets no vibration.
void AndroidHapticTick() {
  static jmethodID method = nullptr;
  static bool looked_up = false;
  auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
  auto activity = static_cast<jobject>(SDL_GetAndroidActivity());
  if (!env || !activity) return;
  if (!looked_up) {
    looked_up = true;
    jclass cls = env->GetObjectClass(activity);
    method = env->GetMethodID(cls, "performHapticTick", "()V");
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      method = nullptr;
    }
    env->DeleteLocalRef(cls);
  }
  if (method) {
    env->CallVoidMethod(activity, method);
    if (env->ExceptionCheck()) env->ExceptionClear();
  }
  env->DeleteLocalRef(activity);
}
}  // namespace
#endif

X_STATUS TouchInputDriver::Setup() {
#if REX_PLATFORM_ANDROID
  TouchControls::Get().SetPressFeedback(AndroidHapticTick);
#endif
  // android-port (vc10): the built-in layout from the cvars mk9.toml set (touch_map_*, touch_controls_movement).
  TouchControls::Get().ResetToDefaultLayout();
  // A layout of the player's own (touch_layout.toml next to mk9.toml) replaces the built-in one.
  const auto folder = rex::filesystem::GetExecutableFolder();
  if (!folder.empty()) {
    std::string error;
    const auto path = folder / "touch_layout.toml";
    if (TouchControls::Get().LoadLayout(path, &error)) {
      REXLOG_INFO("[touch] layout {}", path.string());
    } else if (!error.empty()) {
      REXLOG_WARN("[touch] {} (built-in layout kept)", error);
    }
  }
  if (TouchControlsEnabled() && SDL_WasInit(SDL_INIT_EVENTS)) {
    watch_installed_ = SDL_AddEventWatch(TouchEventWatch, this);
  }
  REXLOG_INFO("[touch] fingers via {}", watch_installed_ ? "SDL event watch (delivery thread)" : "window events");
  return X_STATUS_SUCCESS;
}

void TouchInputDriver::UpdatePhysicalPads() {
  // SDL keeps the list of connected gamepads current on its own (the SDL driver opens them); counting
  // them here is what hides the pad in "auto" mode as soon as a Bluetooth or USB controller connects.
  // SDL_HasGamepad: no allocation (SDL_GetGamepads allocated a list on every poll of the game).
  const int count = (SDL_WasInit(SDL_INIT_GAMEPAD) && SDL_HasGamepad()) ? 1 : 0;
  TouchControls::Get().SetPhysicalPadCount(count);
}

void TouchInputDriver::EnumerateDevices(std::vector<DeviceInfo>& out) {
  UpdatePhysicalPads();
  if (!TouchControls::Get().Visible()) {
    return;
  }
  DeviceInfo info;
  info.id = kTouchDevice;
  info.name = "Touch screen";
  info.synthetic = true;
  out.push_back(info);
}

X_RESULT TouchInputDriver::GetDeviceState(DeviceId id, X_INPUT_STATE* out_state) {
  if (id != kTouchDevice) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  // (InputSystem::GetState already refreshed the pad count through EnumerateDevices.)
  if (!TouchControls::Get().Visible()) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  if (out_state) {
    static uint32_t packet = 0;
    std::memset(out_state, 0, sizeof(*out_state));
    out_state->gamepad = TouchControls::Get().Snapshot();
    out_state->packet_number = ++packet;
  }
  return X_ERROR_SUCCESS;
}

X_RESULT TouchInputDriver::GetDeviceCapabilities(DeviceId id, uint32_t /*flags*/,
                                                 X_INPUT_CAPABILITIES* out_caps) {
  if (id != kTouchDevice) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  if (out_caps) {
    std::memset(out_caps, 0, sizeof(*out_caps));
    out_caps->type = 0x01;      // XINPUT_DEVTYPE_GAMEPAD
    out_caps->sub_type = 0x01;  // XINPUT_DEVSUBTYPE_GAMEPAD
    out_caps->gamepad.buttons = 0xFFFF;
    out_caps->gamepad.left_trigger = 0xFF;
    out_caps->gamepad.right_trigger = 0xFF;
    out_caps->gamepad.thumb_lx = static_cast<int16_t>(0x7FFF);
    out_caps->gamepad.thumb_ly = static_cast<int16_t>(0x7FFF);
  }
  return X_ERROR_SUCCESS;
}

X_RESULT TouchInputDriver::SetDeviceVibration(DeviceId id, X_INPUT_VIBRATION* /*vibration*/) {
  return id == kTouchDevice ? X_ERROR_SUCCESS : X_ERROR_DEVICE_NOT_CONNECTED;
}

X_RESULT TouchInputDriver::GetDeviceKeystroke(DeviceId id, uint32_t /*flags*/, X_INPUT_KEYSTROKE* out_keystroke) {
  if (id != kTouchDevice) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  if (!out_keystroke) {
    return X_ERROR_BAD_ARGUMENTS;
  }
  // Menus read key events: one down / up per change of the pad's buttons (as the SDL pad driver does), with the
  // same key repeat (400 ms, then every 100 ms). Directions come from the d-pad bits only (the stick mirrors them).
  using VK = rex::ui::VirtualKey;
  static constexpr VK kKeys[18] = {
      VK::kXInputPadDpadUp,    VK::kXInputPadDpadDown,   VK::kXInputPadDpadLeft, VK::kXInputPadDpadRight,
      VK::kXInputPadStart,     VK::kXInputPadBack,       VK::kXInputPadLThumbPress, VK::kXInputPadRThumbPress,
      VK::kXInputPadLShoulder, VK::kXInputPadRShoulder,  VK::kNone,              VK::kNone,
      VK::kXInputPadA,         VK::kXInputPadB,          VK::kXInputPadX,        VK::kXInputPadY,
      VK::kXInputPadLTrigger,  VK::kXInputPadRTrigger,
  };
  const X_INPUT_GAMEPAD pad = TouchControls::Get().Snapshot();
  const uint32_t now_bits = (is_active() ? (uint32_t(uint16_t(pad.buttons)) | (pad.left_trigger ? 1u << 16 : 0u) |
                                            (pad.right_trigger ? 1u << 17 : 0u))
                                         : 0u);
  const uint32_t now_ms = rex::chrono::Clock::QueryGuestUptimeMillis();
  auto fill = [&](int bit, uint16_t flags) {
    std::memset(out_keystroke, 0, sizeof(*out_keystroke));
    out_keystroke->virtual_key = uint16_t(kKeys[bit]);
    out_keystroke->flags = flags;
    out_keystroke->user_index = 0;  // InputSystem stamps the guest user
  };
  const uint32_t changed = now_bits ^ key_reported_;
  // Ups first, then downs (as XInput).
  for (int pass = 0; pass < 2; ++pass) {
    for (int bit = 0; bit < 18; ++bit) {
      const uint32_t mask = 1u << bit;
      if (!(changed & mask) || kKeys[bit] == VK::kNone) continue;
      const bool down = (now_bits & mask) != 0;
      if (pass == 0 && !down) {
        key_reported_ &= ~mask;
        if (key_repeat_bit_ == bit) key_repeat_bit_ = -1;
        fill(bit, X_INPUT_KEYSTROKE_KEYUP);
        return X_ERROR_SUCCESS;
      }
      if (pass == 1 && down) {
        key_reported_ |= mask;
        key_repeat_bit_ = bit;
        key_repeat_time_ = now_ms;
        key_repeating_ = false;
        fill(bit, X_INPUT_KEYSTROKE_KEYDOWN);
        return X_ERROR_SUCCESS;
      }
    }
  }
  if (key_repeat_bit_ >= 0 && (key_reported_ & (1u << key_repeat_bit_))) {
    const uint32_t wait = key_repeating_ ? 100u : 400u;
    if (now_ms - key_repeat_time_ >= wait) {
      key_repeating_ = true;
      key_repeat_time_ = now_ms;
      fill(key_repeat_bit_, X_INPUT_KEYSTROKE_KEYDOWN | X_INPUT_KEYSTROKE_REPEAT);
      return X_ERROR_SUCCESS;
    }
  }
  return X_ERROR_EMPTY;
}

void TouchInputDriver::OnWindowAvailable(rex::ui::Window* window) {
  if (attached_window_ == window) {
    return;
  }
  Detach();
  attached_window_ = window;
  if (window) {
    window->AddInputListener(this, window_z_order());
    window->AddListener(this);
    UpdateLayout();
  }
}

void TouchInputDriver::Detach() {
  if (attached_window_) {
    attached_window_->RemoveInputListener(this);
    attached_window_->RemoveListener(this);
    attached_window_ = nullptr;
  }
  TouchControls::Get().ReleaseAll();
}

void TouchInputDriver::UpdateLayout() {
  if (!attached_window_) return;
  // The SDL window (one on Android): its safe area keeps the pad off the cut-out and the gesture bars.
  int count = 0;
  SDL_Window* sdl_window = nullptr;
  if (SDL_Window** windows = SDL_GetWindows(&count)) {
    if (count > 0) sdl_window = windows[0];
    SDL_free(windows);
  }
  if (sdl_window) {
    LayoutFromSDLWindow(sdl_window);
  } else {
    TouchControls::Get().Layout(float(attached_window_->GetActualPhysicalWidth()),
                                float(attached_window_->GetActualPhysicalHeight()));
  }
}

void TouchInputDriver::OnTouchEvent(rex::ui::TouchEvent& e) {
  if (watch_installed_) {
    // Already applied by the event watch when SDL received it; keep pad fingers away from the listeners below.
    if (TouchControls::Get().OwnsPointer(e.pointer_id())) e.set_handled(true);
    return;
  }
  if (!TouchControls::Get().HasLayout()) UpdateLayout();
  if (TouchControls::Get().HandleTouch(e.pointer_id(), int(e.action()), e.x(), e.y())) {
    e.set_handled(true);
  }
}

void TouchInputDriver::OnClosing(rex::ui::UIEvent& /*e*/) { Detach(); }

void TouchInputDriver::OnLostFocus(rex::ui::UISetupEvent& /*e*/) { TouchControls::Get().ReleaseAll(); }

void TouchInputDriver::OnResize(rex::ui::UISetupEvent& /*e*/) { UpdateLayout(); }

}  // namespace rex::input::touch
