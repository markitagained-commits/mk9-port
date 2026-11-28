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

#include <rex/filesystem.h>
#include <rex/input/touch/touch_controls.h>
#include <rex/logging.h>
#include <rex/platform.h>
#include <rex/ui/ui_event.h>

#if REX_PLATFORM_ANDROID
#include <jni.h>
#endif

namespace rex::input::touch {

namespace {
constexpr DeviceId kTouchDevice = static_cast<DeviceId>(0x544F5543);  // "TOUC"
}  // namespace

TouchInputDriver::TouchInputDriver(rex::ui::Window* window, size_t window_z_order)
    : InputDriver(window, window_z_order) {}

TouchInputDriver::~TouchInputDriver() { Detach(); }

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
  return X_STATUS_SUCCESS;
}

void TouchInputDriver::UpdatePhysicalPads() {
  // SDL keeps the list of connected gamepads current on its own (the SDL driver opens them); counting
  // them here is what hides the pad in "auto" mode as soon as a Bluetooth or USB controller connects.
  int count = 0;
  if (SDL_WasInit(SDL_INIT_GAMEPAD)) {
    if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
      SDL_free(ids);
    }
  }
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
  UpdatePhysicalPads();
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

X_RESULT TouchInputDriver::GetDeviceKeystroke(DeviceId id, uint32_t /*flags*/,
                                              X_INPUT_KEYSTROKE* /*out_keystroke*/) {
  return id == kTouchDevice ? X_ERROR_EMPTY : X_ERROR_DEVICE_NOT_CONNECTED;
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
    TouchControls::Get().Layout(float(window->GetActualPhysicalWidth()),
                                float(window->GetActualPhysicalHeight()));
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

void TouchInputDriver::OnTouchEvent(rex::ui::TouchEvent& e) {
  if (attached_window_) {
    TouchControls::Get().Layout(float(attached_window_->GetActualPhysicalWidth()),
                                float(attached_window_->GetActualPhysicalHeight()));
  }
  if (TouchControls::Get().HandleTouch(e.pointer_id(), int(e.action()), e.x(), e.y())) {
    e.set_handled(true);
  }
}

void TouchInputDriver::OnClosing(rex::ui::UIEvent& /*e*/) { Detach(); }

void TouchInputDriver::OnLostFocus(rex::ui::UISetupEvent& /*e*/) { TouchControls::Get().ReleaseAll(); }

void TouchInputDriver::OnResize(rex::ui::UISetupEvent& /*e*/) {
  if (attached_window_) {
    TouchControls::Get().Layout(float(attached_window_->GetActualPhysicalWidth()),
                                float(attached_window_->GetActualPhysicalHeight()));
  }
}

}  // namespace rex::input::touch
