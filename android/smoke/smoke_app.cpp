// android-port (2026-11-28): placeholder app for CI's Android link check (android/smoke/CMakeLists.txt). It has no
// game code: an empty function table, so the runtime links exactly as it does under the real game.
#include <memory>

#include <rex/image_info.h>
#include <rex/rex_app.h>
#include <rex/ui/windowed_app.h>

namespace {

const rex::PPCImageInfo kSmokeImage{0, 0, 0, 0, nullptr};

class SmokeApp : public rex::ReXApp {
 public:
  using rex::ReXApp::ReXApp;
  static std::unique_ptr<rex::ui::WindowedApp> Create(rex::ui::WindowedAppContext& ctx) {
    return std::unique_ptr<SmokeApp>(new SmokeApp(ctx, "rex_android_smoke", kSmokeImage));
  }
};

}  // namespace

REX_DEFINE_APP(rex_android_smoke, SmokeApp::Create)
